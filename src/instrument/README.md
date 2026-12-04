# instrument/ — what a host plays

> Deleted 2026-12-03 (REQ-device-14): DrumMachine, Sampler, FMSynth, MultiSampler (and Sfz), GranularSampler, Bass808 and Guitar — the user kept only Pulsar and Drum Factory. Their math is in git history.

| class | what | requirement |
|---|---|---|
| `Instrument` | the interface: notes in, samples **added** into the host's buffers out | REQ-inst-1 |
| `BasicSynth` | two-oscillator subtractive polysynth, 16 voices — an oscillator may play a wavetable (the registry's "wavetable") | REQ-synth2-1…5, REQ-wavetable-3 |
| `Piano` | the physical piano (`physical/PianoEngine`) as an instrument, 16 voices | REQ-inst-piano-1 |

The first host is the Solaris DAW (`apps/solaris` in the umbrella), whose rule is that **all of its
sound lives here** (Solaris R-DSP-1). Sample-accurate timing is the host's job: it splits a block at
every note event and calls `render` per piece, so an instrument never sees a time stamp.

Not to be confused with `synth/SynthEngine`, the ESP32 firmware engine: a fixed 8-voice, 3-oscillator
voice with a shared effects chain, built for a microcontroller's budget. `BasicSynth` reuses the same
`Oscillator` and `ADSREnvelope` but owns a filter per voice and no effects — a DAW puts effects on the
strip, not inside the instrument.

---

## BasicSynth — Math

### Signal flow (per voice, per channel)

```
x[n]  = L1·osc1[n] + L2·osc2[n] + N·noise[n]                         ; osc = Oscillator (PolyBLEP, unison)
y[n]  = SVF_mode( x[n] ; fc[n], res )                                 ; StateVariableFilter::tick, README (S1)…(S6)
out[n] = y[n] · amp[n] · G                                            ; amp = ADSREnvelope (linear stages)
```

### Formulas — `oscFrequency`, `cutoffFor`, `noteOn`

```
(Y1)  hz(m)      = 440 · 2^((m − 69)/12)                              ; m = MIDI note (fractional allowed)
(Y2)  f_osc,k    = hz(note + 12·octave_k + semi_k + fine_k/100)
(Y3)  fc[n]      = clamp( cutoff · 2^(envAmount·fenv[n] + keytrack·(note − 60)/12), 20, 20000 )
(Y4)  G          = 10^(volumeDb/20) · (1 − velocity + velocity·vel/127)   ; the velocity term at note-on, the volume per
                   ; block: g[i] = g_prev + (g − g_prev)·(i+1)/N across a block of N (D-8 — a live volume moves a held note)
(Y5)  allocation: the same note retriggers its voice; else the first idle voice; else the voice
                  with the oldest note-on (smallest age) is stolen
(Y6)  noise seed  = 0x5EED0000 + 16·voice + channel                  ; one generator per voice PER CHANNEL
(Y7)  control grid: every K = 32 samples COUNTED FROM `reset` (mPos), each sounding voice's pitch P is re-set on its
      oscillators — only if it moved (`retune`); render runs in pieces on that grid, so a host's chopping changes nothing
(Y8)  P = to − (to − from)·left/total                                ; a glide: linear in SEMITONES, constant time —
      total = glide·fs/1000 samples, `left` counted down by the samples rendered; no glide: P = the note
(Y9)  P_heard = P + bend·bendRange + mod·vibrato·sin(2π·vibratoRate·mPos/fs)   ; the wheel and the vibrato (`modulation`)
(Y10) mono / legato: ONE voice and a stack of the keys held, the last on top (16 deep). A key pressed: on top; the
      voice slides there (Y8) — mono strikes again (the envelopes from their attack), legato does not while a key is
      held. A key let go that was sounding: back to the key now on top, sliding, never striking; none left: release.
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `osc1/2.wave` | — | sine · saw · square · triangle | saw / square |
| `osc1/2.octave`, `.semi`, `.fine` | (Y2) | −3..3 oct, −12..12 st, −100..100 ct | 0 / −1 oct, +7 ct |
| `osc1/2.level` | L1, L2 | 0..1 | 0.8 / 0.5 |
| `osc1/2.voices`, `.detune` | unison | 1..5, cents (Oscillator's own) | 1, 15 |
| `osc1/2.width` | stereo width w | 0..50 cents: channel c detuned by (c − (C−1)/2)·w (Oscillator's `spreadID`); 0 = mono-identical — REQ-synth2-6 | 0 |
| `noise` | N | 0..1 | 0 |
| `filterMode` | — | LP · BP · HP · notch | LP |
| `cutoff` | (Y3) | Hz | 2400 |
| `resonance` | res | 0..1 → Q 0.707..32 (S5) | 0.25 |
| `envAmount` | (Y3) | octaves at full envelope, −8..8 | 2 |
| `keytrack` | (Y3) | 0..1 (1 = the cutoff follows the note exactly) | 0.5 |
| `filterEnv`, `ampEnv` | fenv, amp | ADSR: ms, ms, 0..1, ms | 3/350/0.25/300 · 3/120/0.8/250 |
| `volumeDb` | (Y4) | dB | −12 |
| `velocity` | (Y4) | 0..1 sensitivity | 0.8 |
| `voice.mode` | (Y10) | poly · mono · legato | poly |
| `voice.glide` | (Y8) | 0..2000 ms (mono / legato only) | 0 |
| `voice.bend` | bendRange (Y9) | 0..24 st at full wheel | 2 |
| `vibrato.depth`, `vibrato.rate` | (Y9) | 0..2 st at full mod wheel · 0.1..20 Hz | 0.5 · 5.5 |
| `pitchBend(a)`, `modWheel(m)` | bend, mod | −1..+1 · 0..1 (REQ-inst-expr-1) | 0 · 0 |

**Why exponential cutoff modulation (Y3).** Pitch is heard logarithmically, so an envelope that adds
*octaves* sweeps evenly by ear, and key tracking of 1 keeps the filter at a fixed interval above the
note — the behaviour of an analog synth's 1 V/oct control voltage.

**The oscillators' own envelopes are gates** (attack 0, decay 0, sustain 1, release 0), opened at
note-on and closed when the amplitude envelope finishes. `Oscillator` owns an ADSR by the library's
voicing model; letting it shape the sound would put an amplitude envelope *before* the filter and
cut the release tail. The amp envelope runs after the filter: oscillators → filter → amplifier.

**Why one noise generator per channel (Y6).** Each block renders one channel and then the next;
a generator shared by the channels hands each one whichever stretch of the sequence the block size
leaves it, so the same notes chopped into blocks of 128 and of 77 sounded different. Found by
Solaris's chunking-determinism test; guarded here by `BasicSynth_noise_does_not_depend_on_block_size`.

**Why an absolute control grid (Y7).** A pitch that moves inside a block (a glide, a vibrato) must be set somewhere
in it; setting it at the start of every `render` would make the output depend on how a host chops time — the rule
the host's own engine is held to (byte-identical however time is chopped). Counting the grid from `reset` makes the
points the same samples whatever the blocks; a still pitch is never re-set, so a patch with no glide, no bend and no
vibrato renders exactly as before. 32 samples is 0.67 ms at 48 kHz: a 5.5 Hz vibrato is 260 steps a cycle; the
glide's midpoint lags its line by at most one step (0.08 st for an octave in 100 ms). **Why glide is linear in
semitones (Y8).** Pitch is heard logarithmically — a constant-time slide even in semitones sounds even; its
midpoint is the two notes' geometric mean in Hz. **Piano and kit** take no bend or wheel (an acoustic piano's
strings are tuned, a pad is a hit): `Instrument::pitchBend` defaults to ignoring it.

**Levels (empirical).** One voice at `volumeDb = 0`, velocity 127, default patch, C4 peaks at 1.41
(two oscillators summing); the default −12 dB puts a note at ≈ 0.35, leaving headroom for chords.

Verified: equal temperament to 0.026 cents (`synth2_equal_temperament`, Python recomputes (Y1));
the filter removes > 25 dB of the energy above 3 kHz at a 300 Hz cutoff, and its envelope makes the
attack > 15 dB brighter than the sustain (`BasicSynth_filter_cutoff_…`); velocity follows (Y4) to
1 %; the 200 ms release is half-way at 100 ms and silent after (`BasicSynth_release_…`).

---

**A table in an oscillator's place (REQ-wavetable-3).** `Osc::table` ≥ 0 sets the oscillator to `Table` on
`Wavetable::builtIn(table)` (or the sound given by `setWavetable` — `kSampleTable`); its position is
`clamp(position + posEnv · e)`, `e` the filter envelope's value — set at the 32-sample grid (Y7) and ramped across it
(generator/README (W7)); a new note's table starts at `position` (e = 0) at once. The built-ins are made in the
constructor, never on an audio thread.

## Piano — Math (REQ-inst-piano-1)

**Why composition, not new math.** The sound is entirely `physical/` — `PianoVoice` (hammer, stiff
inharmonic strings, two polarisations, longitudinal and duplex banks) on one shared `PianoBridge`, pooled
and pedalled by `PianoEngine`; every equation is in `src/physical/README.md`. `Piano` adds only the three
mappings a host needs (`src/instrument/Piano.cpp`):

```
(P1) v_hammer = clamp(v_midi, 1, 127) / 127               noteOn → PianoEngine::noteOnMidi
(P2) out_c += g · limiter_c,   g = 10^(volume_dB / 20)     render → PianoEngine::renderAdd(…, g)
     limiter_c = tanh(drive · Σ voices_c + radiated)       (the engine's soft limiter; Drive = its Tune row)
(P3) allNotesOff = every key up (the pedals stay down);  reset = PianoEngine::silence()
```

| registry parameter | symbol | unit | maps to |
|---|---|---|---|
| `hammer.hardness` `hammer.curve` `hammer.hysteresis` `hammer.relax` | | x, —, —, x | the engine's Tune rows Hardness, FeltCurve, FeltHysteresis, FeltRelax |
| `strings.decay` `.brightness` `.inharmonicity` `.detune` `.growl` `.glide` `.shimmer` `.sing` | | x, x, x, cents, —, x, —, x | Decay, Brightness, Inharmonicity, UnisonDetune, BassGrowl, AttackGlide, TrebleShimmer, Aftersound |
| `body.mix` `body.resonance` | | — | Body, BodyResonance |
| `pedal.sustain` `pedal.soft` | | off/on | `setSustainPedal`, `setUnaCorda` |
| `drive` | drive | — | MasterGain (the limiter's input gain) |
| `volume` | volume_dB | dB | (P2) |

Ranges and defaults are `PianoEngine::tuneSpec`'s — the registry reads them, never restates them.

**Voices.** 16 (a silent voice is skipped, `physical/README.md` ## 13, so the pool's size costs nothing
until notes sound). A voice is taken in this order: never struck; finished; the longest-RELEASED (damped,
then held only by a pedal); only then the oldest held key — so a held bass under an arpeggio is never
stolen while a released note rings (`PianoEngine::allocateVoice`).

**Silence and determinism.** `PianoEngine::silence()` puts every voice back as made — each string's
history zeroed and its damper SEATED at once (`StringPartialBank::silence`), the hammer's last contact
reading (`displacementAtStrike`) zeroed, the envelope Idle, the noise seed and the noise filters reset,
the bridge's modes cleared — and the pool's bookkeeping too (no voice "used"). The constructor ends with
it: a never-struck voice is a damped string, not an undamped one at the constructor's pitch ringing
through the bridge. So the same notes from a `reset()` are the same samples as from a new piano
(`Piano_reset_is_silent_at_once_and_starts_again_the_same`).


## AnalogSynth — Math (REQ-analog-1…6)

A virtual-analog polysynth: what a voltage-controlled synthesizer does, computed. Sources: Välimäki & Huovilainen's
polynomial band-limited steps; Adam Szabo, *How to Emulate the Super Saw* (KTH, 2010) for the JP-8000's unison;
Vadim Zavalishin, *The Art of VA Filter Design* (Native Instruments, 2.1.0) for the ladder. `fs` is the sample rate;
the voice runs at `2·fs`.

```
OSCILLATORS (REQ-analog-1) — wave(), renderVoice()
(A1)  f = 440·2^((P + 12·octave + semi + (fine + drift)/100 − 69)/12)        ; P the voice's pitch (A19)
      φ[n+1] = φ[n] + Δ,  Δ = f/(2·fs) < 0.24                                 ; a phase in [0,1), at twice the rate
(A2)  saw  = 2φ − 1 − b(φ)                    pulse = ±1 (φ < w) + b(φ) − b(φ + 1 − w) − (2w − 1)
      b(φ) = 2·(C(x) − step(x)),  x = φ/Δ (after the step) or (φ − 1)/Δ (before it), |x| < 2
      C(x) = ∫ β³: the cubic B-spline's running integral —
             (2+x)⁴/24 · ½ + 2x/3 − x³/3 − x⁴/8 · ½ + 2x/3 − x³/3 + x⁴/8 · 1 − (2−x)⁴/24   on [−2,−1], [−1,0], [0,1], [1,2]
      — a step smeared over four samples by a kernel whose spectrum is sinc⁴: what is above 2·fs − 20 kHz is already
      60+ dB down before it can fold. The pulse's mean (2w − 1) is taken away, so its width moves no DC.
(A3)  triangle = (4φ − 1 | 3 − 4φ) + 4Δ·(a(φ) − a(φ + ½)),  a = 2·∫(C − step)   ; the same for a corner (slope ±8)
(A4)  down to fs: a 63-tap half-band low-pass — sinc(n/2)/2 under a Kaiser window, β = 8, normalised to 1 at DC —
      flat to 20 kHz, 80 dB down from 28 kHz (what would fold under 20 kHz).
(A5)  y[m] = Σ h[j]·x₂[2m + 1 − j]: the odd phase, so the delay (31 samples at 2·fs) is a whole 15 samples at fs —
      `kLatency`, reported by the device, compensated by a host.

UNISON — the JP-8000's Super Saw (REQ-analog-2) — buildTable(), control()
(A6)  f_k = f·(1 + o_k·d(detune)),  seven voices: o = −0.11002313, −0.06288439, −0.01952356, 0, +0.01991221,
      +0.06216538, +0.10745242 (Szabo's measurements). Another count n: o = ±0.11·|u|^1.55, u evenly over −1 … +1
      — a FIT of the seven (0.0200, 0.0587, 0.11 against 0.0195, 0.0629, 0.110), ours, not measured.
(A7)  d(x) = 10028.7312891634 x¹¹ − 50818.8652045924 x¹⁰ + 111363.4808729368 x⁹ − 138150.6761080548 x⁸
           + 106649.6679158292 x⁷ − 53046.9642751875 x⁶ + 17019.9518580080 x⁵ − 3425.0836591318 x⁴
           + 404.2703938388 x³ − 24.1878824391 x² + 0.6717417634 x + 0.0030115596      ; Szabo's fit of the detune knob:
      gentle for most of its travel, steep at the end.
(A8)  centre = −0.55366·blend + 0.99785;  each side = −0.73764·blend² + 1.2841·blend + 0.044372   ; Szabo's mix law
      (a count other than seven: each side × √(6/sides), the same side power); then ALL × 1/√(Σ gain²): one voice's
      power however many play — ours, so adding voices changes the sound and not the level.
(A9)  the sum of an oscillator's voices → a one-pole high-pass AT f: y = a·(y₋₁ + x − x₋₁), a = e^(−2π·f/(2·fs)).
      The JP-8000 does this: detuned saws beat far below the note, and the high-pass takes that rumble away.
(A9a) each voice starts at a random phase (seeded: the same from `reset`) — free-running oscillators. Seven saws
      starting together are one loud click and a comb; this is the largest single difference from BasicSynth.
(A9b) the sides alternate left and right, the further out the wider: pan = ±spread·|u|, equal power
      (L, R = √2·cos, sin of (pan + 1)·π/4), the centre in the middle.

THE LADDER (REQ-analog-3) — renderVoice()
(A10) four one-pole low-passes in series, each by the trapezoidal rule (Zavalishin's TPT):
      g = tan(π·fc/(2·fs));  G = g/(1 + g);   v = (x − s)·G;  y = v + s;  s ← y + v
      and the fourth fed back, inverted, to the first: u = x − k·y₄. No unit delay in that loop: with
      y₄ = G⁴·u + S,  S = (G³s₁ + G²s₂ + G·s₃ + s₄)/(1 + g),  the loop is solved before the stages run:
      u = (x − k·S)/(1 + k·G⁴).
(A11) k = 4.4·resonance. Each pole turns the phase 45° at fc, four turn it 180°: the loop sings AT the cutoff, from
      k = 4 (resonance 0.91); the rest of the knob lets it grow into the tanh. Measured: 250.0, 1000.0, 4000.0 Hz.
(A12) fc = cutoff·2^(env·fenv + keytrack·(note − 60)/12 + velocity·vel/127 + lfo·LFO), 20 Hz … min(20 kHz, 0.45·fs);
      g moves in a straight line across each grid cell (16 samples): no zipper.
(A13) the drive and the bound: u = tanh((x·c − k·S)/(1 + k·G⁴)),  c = 0.25·10^(drive/20)·(1 + k/2),
      out = y/(0.25·√(10^(drive/20))). 0.25 (EMPIRICAL) is where a full-level saw meets the tanh at drive 0 — 1 % of
      compression: clean; 1 + k/2 gives back half of what resonance takes from the passband; √ leaves half the
      drive's level in the sound. The tanh is applied to the loop's LINEAR solution — one step of the implicit
      equation, not its root — accurate while the signal is small against 1, a soft clip beyond, always bounded.
(A14) low-pass 24: y₄ · low-pass 12: y₂ · band-pass: 2(y₁ − y₂) · high-pass 12: u − 2y₁ + y₂ · off: the mix, untouched.
      Measured: −12.04 dB at the cutoff (four poles at −3.01), −23.3 dB from the 2nd octave above it to the 3rd.

ENVELOPES (REQ-analog-4) — EnvState::tick(), control()
(A15) attack:  L ← L + (1.3 − L)·c,  c = 1 − e^(−ln(1.3/0.3)/(T·rate)) — a capacitor charging toward 1.3 and
      stopped at 1, reached at T. 1.3 (EMPIRICAL, the classic analog shape): fast first, easing in.
(A16) decay:   L ← L + (S − L)·c;  release: L ← L − L·c;  c = 1 − e^(−ln 1000/(T·rate)) — T is the time to −60 dB.
      The amp envelope runs every sample at 2·fs; the filter's on the grid. A voice ends under −80 dB.
(A17) pitch envelope: e ← e − e·c from `amount` semitones at the note's start, T its time to 1/1000.

MODULATION AND VOICE (REQ-analog-5) — control(), lfoValue()
(A18) the LFO: a phase in cycles — from the note's start at `rate` Hz, or beat/length when locked (the song's beat:
      beatOffset + sample/samplesPerBeat) — read as a sine, triangle, falling saw, square or a random step a
      cycle; × min(1, age/fade). It moves the pitch (st), the cutoff (oct), the pulse width, and the level:
      × (1 − amp·(½ − ½·LFO)).
(A19) P = glide + bend·bendRange + LFO·pitch + pitchEnv + wheel·vibrato·sin(2π·vibratoRate·n/fs)
(A20) mono / legato: one voice and a stack of held keys; a glide is linear in semitones over its time.
(A21) drift: each oscillator of each voice sits ±0.4·12·drift cents from true (chosen at the note) and wanders
      ±0.6·12·drift more toward a new random place about six times a second (12 cents EMPIRICAL: at 1, the spread of a
      warm analog polysynth). Seeded.
(A22) sixteen voices: the same note again takes its voice; else an idle one; else the longest released; else the
      oldest. Every modulated value is set on a grid of 16 samples counted from `reset`: the same notes at the same
      samples render the same output whatever the block sizes (tested: 128, 1, and irregular).
(A23) silence costs nothing: a block in which no voice is active, after at least `kTaps` zeros have entered the
      decimator's history, is all zeros out of (A4) — Σ h_j · 0 — so the filter is not run; only the volume's ease (A5)
      steps, a sample at a time, so a render chopped any way is still the same samples. An idle Pulsar on a song's
      track costs its effects' tails and nothing more.
```

| parameter (registry `analog`) | symbol | range | default |
|---|---|---|---|
| `osc1.*`, `osc2.*`: `wave` · `octave` · `semi` · `fine` · `level` · `width` | (A1)–(A3), w | saw / pulse / triangle / sine · ±3 · ±12 st · ±100 ct · 0…1 · 0.05…0.95 | saw · 0 · 0 · 0 · 0.8 (osc 2: 0) · 0.5 |
| `…unison` · `detune` · `blend` · `spread` | (A6)–(A9b) | 1…7 · 0…1 · 0…1 · 0…1 | 1 · 0.3 · 0.5 · 0.7 |
| `sub.level` · `sub.octave` · `sub.wave` · `sub.noise` | under osc 1; white noise | 0…1 · −1 / −2 · sine / square · 0…1 | 0 · −1 · sine · 0 |
| `filter.mode` · `cutoff` · `res` · `drive` | (A14), (A12), (A11), (A13) | 5 modes · 20…20000 Hz · 0…1 · 0…24 dB | low-pass 24 · 20000 · 0 · 0 |
| `filter.env` · `keytrack` · `velocity` | (A12) | ±8 oct · 0…1 · 0…4 oct | 0 · 0 · 0 |
| `fenv.*`, `amp.*`: `attack` · `decay` · `sustain` · `release` | (A15)–(A16) | 0…10000 ms · 0…1 | 3, 400, 0.5, 300 · 3, 300, 0.8, 250 |
| `penv.amount` · `penv.decay` | (A17) | ±24 st · 1…5000 ms | 0 · 80 |
| `lfo.shape` · `rate` · `sync` · `fade` · `pitch` · `cutoff` · `amp` · `width` | (A18) | 5 shapes · 0.01…30 Hz · free or 16 lengths · 0…5000 ms · ±24 st · ±4 oct · 0…1 · 0…0.45 | sine · 5 · free · 0 · 0 · 0 · 0 · 0 |
| `voice.mode` · `glide` · `bend` · `drift` · `phase` | (A20), (A19), (A21), (A9a) | poly / mono / legato · 0…2000 ms · 0…24 st · 0…1 · free / reset | poly · 0 · 2 · 0.15 · free |
| `vibrato.depth` · `vibrato.rate` · `volume` · `velocity` | (A19); G = 10^(dB/20)·(1 − v + v·vel/127) | 0…2 st · 0.1…20 Hz · −60…+6 dB · 0…1 | 0.5 · 5.5 · −12 · 0.6 |

**Measured** (`unittest/analogTests.cpp`, `tests/run_integration.py`): a 2.96 kHz saw's and pulse's strongest alias
under 18 kHz is 85.9 dB under the fundamental, a triangle's 114.5 dB (the two-point step it began with: 57 dB); seven
unison voices stand 43–47 dB over the gap between two and are within 2.2 dB of one voice's level (the high-pass's bite);
the output is the oscillator exactly 15 samples late; nothing is allocated while playing.

**Known limits.** The cubic step's kernel droops the top octave a little (−0.2 dB at 6 kHz, −2.5 dB at 20 kHz for a
step's own spectrum). The tanh (A13) is one step of the nonlinear equation; at high drive AND high resonance its
harmonics above 2·fs − 20 kHz fold (2× is the oversampling it has). Sixteen voices of two seven-voice oscillators are
448 oscillator steps a sample.

## Pulsar — Math (REQ-pulsar-1…8)

Pulsar has no class of its own in this directory and no sound of its own: it is the registry type `pulsar`
(`device/DeviceRegistry.cpp`, `PulsarDevice`), a composition of devices documented where they live.

### Signal flow

```
notes ─┬▶ analog (AnalogSynth, (A1)–(A23)) ──────────────┐
       └▶ [wavetable layer] ─▶ delay of 15 samples (P5) ──┴▶ + ─▶ [Distortion] ─▶ [Crusher] ─▶ [Vowel] ─▶ [FX Filter]
   ─▶ [Multiband] ─▶ [Pump] ─▶ [Phaser] ─▶ [Flanger] ─▶ [Chorus] ─▶ [Delay] ─▶ [Reverb] ─▶ [Tone] ─▶ [Width] ─▶ + out

LFO 1…3, Env 1…3, Macro 1…4, mod wheel ─▶ matrix (8 slots) ─▶ any continuous parameter above (P7)
```

A part in brackets is skipped while its `on` is off. The order is the one a patch is built in: grit and bits first,
so everything after shapes the distorted sound; the vowel and the filter over that; dynamics before the beat's pump,
so the compressor does not undo the ducking; the moving effects and the echoes before the room; tone and width last.

### Formulas

- **(P1) the block.** A piece is at most 256 frames and never crosses the matrix's grid (P7). For each: `bus = 0`; the
  voice ADDS into `bus`; the layer, when on, adds into it (P5); each slot that is on transforms `bus` in place, in the
  signal's order; `out += bus`. With everything off `out += voice` — REQ-pulsar-2's equality to the bit.
- **(P2) a control.** A Pulsar parameter `<slot>.<x>` is a list of the child's parameters; a write stores the clamped
  value and writes it to each. Its range, unit and taper are the FIRST target's `ParamSpec`. `comp.threshold` and
  `comp.ratio` write all three bands; `comp.gain` the multiband's `output`; `tone.low` / `tone.high` the EQ's shelves.
- **(P3) the beat.** The transport a host sets is handed to the voice and to every slot before each piece, with `sample`
  advanced by the frames already rendered in the block (REQ-device-12).
- **(P4) latency** = the voice's (`AnalogSynth::kLatency`, 15 samples). No slot adds any.
- **(P5) the layer.** `y[n] = wavetable[n − 15]`: a 15-sample line per channel, so the layer is as late as the voice's
  half-band makes the voice. Fifteen of the voice's parameters are written to the layer too, by name (the envelopes,
  `voice.mode`, `.glide`, `.bend`, the vibrato, `volume`, `velocity`); a test holds their ranges equal in both types.
  The layer's second oscillator and noise are off and its filter does not follow the keys.
- **(P6) parameter order.** The analog synth's 58, the first eight slots' 33, then — appended — five slots, the layer,
  the LFOs, the macros, the matrix: 161. A slot's place in the SIGNAL is its `chain` rank, not its place in the list.
- **(P7) the matrix.** At each grid point `g = 64·k` samples from `reset` (and at a note struck on one), for every
  destination `d` named by an active slot: `n_d = clamp(N_d(base_d) + Σ_k amount_k · s_k, 0, 1)`, `value_d = N_d⁻¹(n_d)`,
  where `N_d` is `normalizedFromValue` of d's own spec (so a cutoff moves in octaves, a level linearly) and `s_k` is the
  slot's source: an LFO in −1 … 1, a macro or the wheel in 0 … 1. `value_d` goes to the children only when it changed;
  a destination no slot names any more gets `base_d` back. A host's write to a modulated parameter changes `base_d`
  and is heard from the next grid point.
- **(P8) an LFO.** `cycles = rate · t / fs` (free; `t` samples from `reset`) or `beat / L` (locked; `L` the note
  value in beats, `beat` the song's — the transport's, or 120 bpm from `reset` when a host gives none); `p = frac(cycles)`.
  sine `sin 2πp` · triangle `1 − 4|p − ½|` · saw down `1 − 2p` · saw up `2p − 1` · square `±1` · random: a hash of
  `floor(cycles)` and the LFO's number, mapped to −1 … 1.
- **(P10) an envelope of the keys** (REQ-pulsar-9). One a source, for the whole instrument, stepped once a grid point
  (`Δ = 64/fs` s): attack `e += Δ/A` to 1; then decay `e −= (1 − S)·Δ/D` down to `S`; release `e −= e₀·Δ/R` to 0, `e₀`
  its level when the last key was let go. A stage shorter than a step is done in that step. A key struck sets the
  attack stage from the current level. `lfo 3` is (P8) with its own three parameters. Sources by index: 0 none, 1–2
  LFO 1–2, 3–6 the macros, 7 the mod wheel, 8 LFO 3, 9–11 Env 1–3.
- **(P11) an LFO's own curve** (REQ-pulsar-10). Shape `custom`: `value(p) = clamp(C(p), −1, 1)` with `C` the monotone
  cubic through the LFO's points (`functional/MonotoneCurve.h`, its header gives the tangents and the Hermite basis),
  `p = frac(cycles)` of (P8). Measured: through its points to 1e-12, never past ±1 between them, two points at one x a
  step (1 at 0.49, −1 at 0.51); a drawn step at 2 Hz on a level — 0.00000 rms while up, 0.137 while down.
- **(P9) what the matrix may not move**: `volume`, `tone.low`, `tone.high` — each ramps a write over the next call,
  so a value changing every grid point would be heard differently at different block sizes.

**Measured** (`unittest/pulsarTests.cpp`): rack off, 0 of 96 000 samples differ from `analog`; each of the thirteen
slots on alone moves the sound and, off again, the dry voice is back exactly; the layer alone starts at sample 15; a
macro at 1 with amount −1 on the cutoff is the cutoff at 20 Hz, to the bit; a 2 Hz square on a level: 0.00000 rms in
its first half, 0.137 in its second; the whole instrument on with eight slots moving: 0 of 72 000 samples differ
between three ways of cutting time; each of the 87 destinations walked alone: 0 differ; nothing allocated after
warm-up. Found on the way: the registry's `filter` ran a channel at a time over one parameter clock, so a moving
cutoff changed the render with the block size (1086 samples) — it now runs frame by frame.

## DrumFactory — Math (REQ-drumfactory-1…6)

A drum is one sample and the note it is. The math is how a kick recipe becomes a sample, and how a sample is played
at another note.

- **(D1) a kick's phase** follows its pitch curve: `φ[n] = φ[n−1] + f(P(t_n))/fs`, `P` the breakpoint curve (ms → MIDI
  note, straight between points, held after the last), `f(m) = 440·2^((m−69)/12)`.
- **(D2) its tone**: `s = sin 2πφ + tone·(½ sin 4πφ + 0.33 sin 6πφ)`.
- **(D3) its click**: a burst of the library's LCG noise (seeded the same every time: a render is pure),
  `click·u·e^(−t/2.5 ms)·1.2`, `u` uniform in [−1, 1).
- **(D4) its level and drive**: `y = 0.9·clamp(tanh(g·s·L(t))/tanh g, −1, 1)`, `L` the level curve, `g = 1 + 7·drive`.
- **(D5) playing it**: a voice steps through the sample by `Δ = (fs_sample/fs_out)·2^((key − root + tune/100)/12)` per
  output sample, four-point Catmull-Rom between samples; at `key = root` and equal rates `Δ = 1`: the sample as drawn.
- **(D6) the fade**, in the sample's own time `τ = 1000·pos/fs_sample` ms: gain 1 before `fade.start`; then
  `g(x)`, `x = (τ − start)/length`: smooth `r²(3 − 2r)`, linear `r`, fast `r³`, slow `1 − x³` (`r = 1 − x`); the
  voice ends at `start + length`.
- **(D7) the noise layer** (REQ-drumfactory-7): white noise `w[n]` from a seeded LCG (its own seed: a render is pure),
  level `noise`, through a high-pass at `noiseLow` then a low-pass at `noiseHigh` — each an RBJ biquad, Q = 1/√2
  (`Biquad::design`), run in transposed direct form II — times its own envelope `N(t)` (`noiseLevel`; the body's `L`
  when it has none). A snare is a short body under this band; a clap is the band alone, `N` a few bursts.
- **(D8) the metal ring**: `m[n] = (1.6/6)·Σ_q sgn(sin 2π φ_q)`, six square partials with `φ_q` advancing at `r_q·f(t)`,
  `r = {1, 1.4471, 1.6170, 1.9265, 2.5028, 2.6637}` — the inharmonic ratios a drum machine's cymbal is made of — added
  to the noise BEFORE the band, level `metal`, so the band and `N(t)` shape it too. A hat is this ring and noise, high-passed.
- **(D9) the level**: the sum `body·(D2)·L(t) + band((D7) + (D8))·N(t)` goes through (D4); then a recipe whose peak is
  under 0.6 is scaled to 0.8 (a band of noise sits far under a sine's level) — every drum starts loud enough, none past 0.9.

**Measured** (`unittest/drumFactoryTests.cpp`): every kick's body within 0.01 cent of its root, peak ≤ 0.9; a 110 Hz
drawing with root A2 plays 110.000 Hz at A2, 220.000 at A3, 164.814 at E3, 82.407 at E2, 110.0 from a 44.1 kHz
recording; tune −50 is 50 cents flatter; a linear fade 100 + 200 ms on a level of 0.5: 0.500 before, 0.250 half way,
0.000 after — and an octave up the same points come at half the time; three ways of cutting time give the same
samples; nothing allocated after warm-up. A mutant that turned the transposition upside down failed two tests.
