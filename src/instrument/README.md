# instrument/ — what a host plays

> Deleted 2026-12-03 (REQ-device-14): DrumMachine, Sampler, FMSynth, MultiSampler (and Sfz), GranularSampler, Bass808 and Guitar — the user kept only Pulsar and Drum Factory. Their math is in git history.
>
> **Moved 2026-12-04:** `AnalogSynth` (Pulsar's voice) and `DrumFactory` are no longer in this library: each arstro
> instrument is one folder in the arstro umbrella — `apps/solaris/instrument/<name>/` (its sound in `dsp/`, built from
> this library's building blocks). What stays here is what instruments are MADE of.

| class | what | requirement |
|---|---|---|
| `Instrument` | the interface: notes in, samples **added** into the host's buffers out | REQ-inst-1 |
| `BasicSynth` | two-oscillator subtractive polysynth, 16 voices — an oscillator may play a wavetable (the registry's "wavetable") | REQ-synth2-1…5, REQ-wavetable-3 |
| `Piano` | the physical piano (`physical/PianoEngine`) as an instrument, 16 voices | REQ-inst-piano-1 |

The first host is the Solaris DAW (`apps/solaris` in the umbrella): its building blocks live here, its instruments'
sound in their own folders (Solaris R-DSP-1, amended 2026-12-04). Sample-accurate timing is the host's job: it splits a block at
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
