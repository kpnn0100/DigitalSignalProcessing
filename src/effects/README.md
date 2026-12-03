# effects/ — The effects chain

> Deleted 2026-12-03 (REQ-device-14): Limiter, Gate, TransientShaper, DeEsser, Saturator, Convolver, PitchShifter and Vocoder. What remains here is a library of Pulsar's rack (and Compressor, which its multiband and arstrobench use); none is a device of its own — the registry offers Pulsar and Drum Factory only.

Applied to the mixed voice output, **in this fixed order**:

```
Compressor ▶ Overdrive ▶ Chorus ▶ Repeater(echo) ▶ Reverb
```

Each is a channel-aware `SignalProcessor` (or `Block`). The chain itself is a serial
`Block`, so it composes uniformly. `Reverb` already exists and is reused as-is.

> Status: DESIGN. 🆕 = new class, ♻️ = reuse existing.

---

## 🆕 `Compressor : SignalProcessor`

Dynamic range compression.

```cpp
enum PropertyIndex {
    thresholdID,  // dB
    ratioID,      // e.g. 4 => 4:1
    attackID,     // SAMPLE COUNT (ms → samples at setter)
    releaseID,    // SAMPLE COUNT
    makeupGainID, // linear
    propertyCount
};
```

- Envelope follower (peak/RMS) with attack/release **in samples**; gain computer applies
  threshold/ratio; makeup gain at the end.
- **Per-channel** follower state, but **shared gain reduction** option for stereo-linked
  behavior is an open question (see below).
- Reuse: `Gain` can apply makeup; the detector is new.

## 🆕 `Overdrive : SignalProcessor`

Waveshaping distortion.

```cpp
enum PropertyIndex {
    driveID,  // pre-gain into the shaper
    toneID,   // post low-pass cutoff (reuses LowPassFilter)
    levelID,  // output trim
    propertyCount
};
```

- Stateless waveshaper (e.g. `tanh(drive * x)`) → cheap, good for the benchmark.
- `tone` reuses `equalizer/LowPassFilter` after the shaper.
- ♻️ `equalizer/LowPassFilter`, ♻️ `Gain`.

## 🆕 `Chorus : SignalProcessor`

Modulated short delay for thickening/width.

```cpp
enum PropertyIndex {
    rateID,    // LFO rate — stored as per-sample phase increment (Hz → samples)
    depthID,   // modulation depth in samples
    mixID,     // dry/wet
    baseDelayID, // center delay in samples
    propertyCount
};
```

- ♻️ Reuses `simpleProcessor/Delay` (interpolated — REQ-delay-1, linear between samples since D-18 — modulatable delay — the
  README calls out its Doppler capability). The LFO modulates the delay's read position.
- **Per-channel LFO phase** (channel-aware base) gives true stereo chorus width with one
  instance — exactly the kind of "different chain per channel" the base now supports.
- LFO advances by **sample count**.

## 🆕 `Repeater : SignalProcessor` (echo / "echo echo echo")

Feedback echo where **each repeat is quieter and progressively low-passed**.

```cpp
enum PropertyIndex {
    delayID,        // echo spacing — SAMPLE COUNT (ms → samples)
    feedbackID,     // volume reduction per repeat as a fraction (the "reduce %")
    toneCutoffID,   // low-pass cutoff applied in the feedback path each repeat
    mixID,          // dry/wet
    propertyCount
};
```

- ♻️ Built from `base/FeedbackBlock` + `simpleProcessor/Delay` + `equalizer/LowPassFilter`:
  the feedback path = `Delay` → `LowPassFilter` → gain(`feedback`). Because the low-pass
  sits *inside* the feedback loop, every repeat is cut a little more — the requested
  "cut off every repeat" behavior falls out naturally.
- `feedback` is the per-repeat "reduce % in volume."
- All timing in **samples**.
- This is distinct from `functional/ProcessorRepeater` (a compile-time chain of copies);
  the name overlap is noted — this one is a runtime feedback echo.

## ♻️ `Reverb` (reused from `reverb/`)

Existing `reverb/Reverb` (diffuse + feedback network, low/high cut). Reused, with two
changes during the channel-aware migration: (1) it now holds **one BasicReverb network per
channel** (true stereo, no L/R bleed); (2) a **dry/wet mix** was added (`setMix`, param
`RV_MIX`) so that as the final serial stage it doesn't replace the signal with only the
attenuated wet tail. Sits last in the chain.

---

## Chain assembly

```cpp
Block fx;                 // serial
fx.add(&compressor);
fx.add(&overdrive);
fx.add(&chorus);
fx.add(&repeater);
fx.add(&reverb);
// fx.out(sample, channel) runs the whole chain for that channel
```

Per-channel state in each effect means stereo image is preserved/created without manual
duplication. If L and R should differ (e.g. ping-pong echo), `add(proc, channel)` lets the
chain diverge.

## Reuse map (summary)

| Effect | Reuses |
|---|---|
| Compressor | `Gain` (makeup); new detector |
| Overdrive | `LowPassFilter` (tone), `Gain` |
| Chorus | `Delay` (modulated), per-channel LFO |
| Repeater | `FeedbackBlock` + `Delay` + `LowPassFilter` + `Gain` |
| Reverb | `reverb/Reverb` as-is |

## Open questions for review

1. **Compressor stereo linking:** independent per-channel gain reduction (simplest) vs.
   linked (max of both channels → stable stereo image). Default: independent for now.
2. **Reverb:** keep the existing `Reverb` as the only reverb, or expose more of its params
   (diffusion, low/high cut) over UART? Default: expose what it already has.
3. **Echo stereo:** plain (same on both channels) vs. ping-pong. Default: plain; ping-pong
   is a later option via per-channel delay times.

## Math — `Compressor.cpp` (with its sidechain, REQ-fx-sidechain-1)

```
(C1)  level[n] = |x[n]|                      ; plain:  the input itself            (`process`)
      level[n] = |k[n]|                      ; keyed:  the KEY, another track      (`processBlock`, sidechain on)
                                             ;         no key handed in → k = 0
(C2)  a = e^(−1/Ta),  r = e^(−1/Tr)          ; Ta, Tr = attack, release in samples (ms · fs / 1000)  (`update`)
      env[n] = a·(env[n−1] − level[n]) + level[n]   if level[n] > env[n−1]     (attack)
             = r·(env[n−1] − level[n]) + level[n]   otherwise                  (release)
(C3)  over  = 20·log10(env + 1e−9) − T       ; T = threshold dB
      cut   = max(0, over) · (1 − 1/R)       ; R = ratio
(C4)  y[n]  = x[n] · 10^(−cut/20) · makeup   ; the gain always applies to the INPUT   (`compress`)
```

| setter | unit | symbol |
|---|---|---|
| `setThresholdDb` | dB | T |
| `setRatio` | :1 | R |
| `setAttackMs` / `setReleaseMs` | ms | Ta, Tr (stored in samples) |
| `setMakeupGain` | linear | makeup |
| `setSidechain`, `setKey` | on/off, buffers | which level (C1) reads |

Per channel; a key with fewer channels than the input repeats its last. Keyed by a steady 0 dBFS key,
−30 dB at 4:1 cuts (0 + 30)·¾ = 22.5 dB however quiet the input (`Compressor_sidechain_ducks_on_the_key_not_the_input`);
a kick every half second dips a bass 20.6 dB within 40 ms (`sidechain_pump`).

## Math — `MultibandCompressor.cpp` (REQ-fx-multiband-1)

Three bands, each its own `Compressor`, split where the user says. **A composition (rule 1):** the crossovers are
`Biquad::design`'s Butterworth low- and high-passes run in pairs (a Linkwitz-Riley 4th order), the bands' dynamics
the library's `Compressor` ((C1)–(C4)); its own: the split and the all-pass that keeps the sum flat.

```
(MB1) Linkwitz-Riley 4th order at f:  LP_f = B_lp(f)·B_lp(f),  HP_f = B_hp(f)·B_hp(f)   (B a Butterworth biquad, Q 0.7071)
      LP_f + HP_f = AP_f  (an all-pass: |AP| = 1)                                       `MultibandCompressor::process`
(MB2) The bands:  low = AP_f2(LP_f1 x),  mid = LP_f2(HP_f1 x),  high = HP_f2(HP_f1 x)
      low + mid + high = AP_f2(LP_f1 x) + AP_f2(HP_f1 x) = AP_f2(AP_f1 x)  — flat in magnitude, f1 < f2
      (AP_f2 on the low band is LP_f2 + HP_f2, run on it: the same phase the others took)
(MB3) Each band through its own Compressor (threshold, ratio, attack, release, and its gain as makeup)
(MB4) y = (low' + mid' + high') · output
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `low.split`, `high.split` | f1, f2 | Hz (f2 kept above f1 by a fifth) | 200, 2500 |
| `<band>.threshold`, `.ratio`, `.gain` | T, R, makeup | dB, :1, dB | −20, 3, 0 |
| `attack`, `release` | Ta, Tr | ms (all bands) | 10, 150 |
| `output` | — | dB | 0 |

Ratio 1 everywhere: the bands sum to an all-pass — the input's magnitude to 0.01 dB at every frequency.

## Math — `Bitcrusher.cpp` (REQ-fx-bitcrusher-1)

Fewer bits, a lower rate — on purpose, the images and the steps are the sound. **Why not composed:** nothing in the
library rounds or holds; this is two lines of arithmetic.

```
(BC1) The grid:  q = 2^(bits − 1);  y = round(x·q) / q    — mid-tread, a step 1/q; |y − x| ≤ 1/(2q)
      a sine at amplitude a: SNR = 6.02·bits + 1.76 + 20·log10 a dB (the error uniform over a step)
(BC2) The hold:  φ ← φ + min(1, rate/fs) each sample; when φ ≥ 1, φ ← φ − 1 and a new value is taken (BC1 of
      the input then), held until the next — the phase carried, so a rate that does not divide fs holds for
      ⌊fs/rate⌋ or ⌈fs/rate⌉ samples and takes exactly `rate` values a second; at or above fs every sample its own
(BC3) y = out · (mix·held + (1 − mix)·x)
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `bits` | bits | 1 … 24 (whole) | 8 |
| `rate` | rate | Hz 100 … 96000 (log; at or above fs: no hold) | 96000 |
| `mix` | mix | 0 … 1 | 1 |
| `output` | out | dB −24 … +12 | 0 |

8 bits on a sine at 0.9: SNR 49.15 dB against the formula's 49.01; 12 bits 73.13 against 73.09
(`Bitcrusher_rounds_to_its_grid`); at 7 kHz held 6 or 7 samples, 7000 taken a second (`Bitcrusher_holds_at_its_rate`).
(BC1)–(BC3) are `Bitcrusher::process`.

## Math — `Phaser.cpp` (REQ-fx-phaser-1)

Notches swept by an LFO. **Why not composed:** the library has no first-order all-pass (the multiband's are
Linkwitz-Riley biquads, the reverb's diffusion an FDN); the stage is one line, so it is written here.

```
(PH1) A stage — a first-order all-pass, its break frequency f_b (the bilinear transform of (1 − s/ω_b)/(1 + s/ω_b)):
      A(z) = (a + z⁻¹) / (1 + a·z⁻¹),   a = (t − 1)/(t + 1),   t = tan(π·f_b/fs)
      |A| = 1 everywhere;  its phase θ(f) = −2·atan(tan(πf/fs) / t):  0 at DC, −π/2 at f_b, −π at Nyquist
      y = a·v + z;  z ← v − a·y                    (`Phaser::process`; `Phaser::coefficient`)
(PH2) The sweep — a sine in log frequency, the odd channels `stereo` ahead:
      f_b = clamp(f_c · 2^(depth · sin(2π(φ + offset))), 20 Hz, 0.45·fs),  φ ← φ + rate/fs each sample
(PH3) Fed back, a sample on:  v = x + fb·w[n − 1],  w = A^N(v)
(PH4) Mixed:  y = (1 − mix)·x + mix·w
(PH5) Still (depth 0): H(e^jω) = (1 − mix) + mix·A^N / (1 − fb·A^N·e^(−jω));  with fb = 0 and mix ½ it is
      |cos(N·θ/2)| — N/2 notches, where N·θ = −π(2k + 1):
      f_k = (fs/π)·atan(t·tan(π(2k + 1)/(2N))),  k = 0 … N/2 − 1;  0 dB where N·θ is a whole turn (N = 4: at f_b)
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `rate` | rate | Hz 0.01 … 10 (log) | 0.5 |
| `center` | f_c | Hz 100 … 8000 (log) | 800 |
| `depth` | depth | octaves 0 … 4 | 2 |
| `stages` | N | 2 … 12, even | 4 |
| `feedback` | fb | −0.9 … 0.9 | 0.3 |
| `stereo` | offset·360 | degrees 0 … 180 | 90 |
| `mix` | mix | 0 … 1 | 0.5 |

Still, a sine at each f_k cancels to the float floor (4 and 8 stages); with feedback ½ and mix 0.7 every frequency
is (PH5) to 0.0000 dB (`Phaser_notches_where_the_phase_says`); the sweep is (PH2) to 1e−9 (`Phaser_sweeps_its_break`).

## Math — `Vowel.cpp` (REQ-fx-vowel-1)

A sound shaped like a voice saying a vowel — the formant filter that turns a bright synth into a vocal-chop-like lead
with no recording. **Composed:** each formant is the library's RBJ band-pass (`Biquad::design`, constant 0 dB peak);
what is new is the table, the morph between vowels and the redesign as the vowel glides.

```
(VW1) The formants F1, F2, F3 of five vowels, Hz — Peterson & Barney (1952), the men's averages:
      A /ɑ/ 730 1090 2440 · E /ɛ/ 530 1840 2480 · I /i/ 270 2290 3010 · O /ɔ/ 570 840 2410 · U /u/ 300 870 2240
(VW2) Between two vowels (v = a + f, a = ⌊v⌋, 0 ≤ v ≤ 4) each formant moves in log frequency, all moved by `shift`:
      F_k(v) = exp(ln F_k[a] + f·(ln F_k[a+1] − ln F_k[a])) · 2^(shift/12)          (`Vowel::formantHz`)
(VW3) Each band an RBJ band-pass at F_k, its Q from a voice's bandwidth narrowed by the resonance:
      Q_k = F_k / (B_k / resonance),  B = 80, 90, 120 Hz                             (`Vowel::design`)
(VW4) Summed by weight, F2 −4 dB and F3 −10 dB under F1 (a voice's spectral tilt, rounded):
      y_formant = Σ w_k·BP_k(x),  w = 1, 0.63, 0.32;  each band transposed direct form II
(VW5) Mixed and gained:  y = out·((1 − mix)·x + mix·y_formant)
      The vowel glides: v ← v + α·(v_target − v), α = 1 − e^(−1/(fs·t_g)); the bands redesigned every 16 samples it moves.
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `vowel` | v | 0 … 4 (A E I O U and between) | 0 |
| `shift` | shift | semitones −12 … 12 | 0 |
| `resonance` | resonance | 0.5 … 4 | 1 |
| `glide` | t_g | ms 0 … 200 | 20 |
| `mix` | mix | 0 … 1 | 1 |
| `output` | out | dB −24 … 24 | +6 |

Guarded by `Vowel_formants_are_the_table`, `_peaks_at_its_formants` (A's F1 0 dB, F2 −4, F3 −10 within 1.5 dB, 6 kHz
under −20 dB; a tenth off F1 6 dB further down at resonance 4), `_morphs_between_vowels`, `_glides_between_vowels` (and
the bands follow), `_dry_is_the_input`, `_same_in_any_blocks_and_does_not_allocate`; integration `vowel_formants` (a
harmonic-rich tone: A passes 770 Hz 19 dB over 2310, I the other way 15 dB).

## Math — `Shaper.cpp` (REQ-fx-shaper-1)

A volume shaped by the song's beat — the tempo-synced volume LFO electronic music uses for wobbling chords and a pump
without a key. **Why not composed:** the library's LFOs (the phaser's, the flanger's, the chorus's) run free in Hz; this
one must sit on the song's grid, so its phase is read from the host's transport (`Device::Transport`, REQ-device-12),
not accumulated. The rest is one multiply.

```
(SH1) The cycle — a note value P beats long (a beat a quarter note): 1/1 4 · 1/2 2 · 1/4 1 · 1/8 ½ · 1/16 ¼ · 1/32 ⅛ ·
      1/4T ⅔ · 1/8T ⅓ · 1/16T ⅙ · 1/4D 3/2 · 1/8D ¾. The beat at a block's i-th sample, from the transport:
      b = offset + (sample + i) / samplesPerBeat     — (sample + i) a whole number: the same however a render is cut
      φ_c = frac(b / P + phase + (c odd ? stereo : 0))              (`Shaper::process`; `Shaper::beatsOfRate`)
(SH2) The shape's open amount w(φ), 0 the floor, 1 open — each closed where the beat falls but the saw down:
      sine ½ − ½·cos 2πφ · triangle 1 − |2φ − 1| · saw down 1 − φ · saw up φ · square 0 below ½, 1 from ½ ·
      pump (1 − e^(−φ/τ)) / (1 − e^(−1/τ)), τ = 0.18 (empirical: a kick's duck back to 63 % in under a fifth of the
      cycle, as a sidechain's release sounds)                              (`Shaper::shapeAt`)
(SH3) The gain:  g = 1 − depth·(1 − w)
(SH4) A one-pole glide toward it:  ĝ ← ĝ + α·(g − ĝ),  α = 1 − e^(−1/(fs·t_s)),  t_s = smooth (0: ĝ = g)
(SH5) y = x·ĝ
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `rate` | P | a note value, 1/1 … 1/32, triplets, dotted | 1/8 |
| `shape` | w | sine, triangle, saw down, saw up, square, pump | pump |
| `depth` | depth | 0 … 1 | 0.8 |
| `phase` | phase | cycles 0 … 1 | 0 |
| `stereo` | stereo | cycles 0 … 0.5 (the odd channels ahead) | 0 |
| `smooth` | t_s | ms 0 … 20 | 2 |

Without a transport (a host that never says where the song is) it counts its own samples at 120 bpm. Guarded by
`Shaper_follows_the_song_beat` (every sample's gain (SH1)–(SH3) to 1e−12 at an arbitrary place in a song),
`_shapes_open_and_close_on_the_beat`, `_rates_are_note_values`, `_stereo_offsets_the_odd_channels`,
`_smooths_its_edges`, `_same_in_any_blocks_and_does_not_allocate`, `_device_follows_the_transport`; integration
`shaper_on_the_grid` (a sixteenth square at 128 bpm: each closed half under −80 dB, each open half the sine to 0.05 dB).

## Math — `Flanger.cpp` (REQ-fx-flanger-1)

A short delay swept and fed back. **Composed of:** one library `Delay` per channel (interpolated between samples —
REQ-delay-1, which this effect's building found wrong, Solaris D-18) and a raised-cosine LFO — the chorus's shape
with a shorter delay and feedback.

```
(FL1) The sweep — a raised cosine from `delay` to `delay + depth`, the odd channels `stereo` ahead:
      D = max(1, (delay + depth·(1 − cos 2π(φ + offset))/2)·fs/1000) samples,  φ ← φ + rate/fs each sample
(FL2) The line, fed back:  d[n] = s[n − D]  (read(D − 1) before the write: REQ-delay-1's D + 1 back, one fewer)
      s[n] = x[n] + fb·d[n]   (written)
(FL3) Mixed:  y = (1 − mix)·x + mix·d
(FL4) Still at a whole D:  H(e^jω) = (1 − mix) + mix·e^(−jωD) / (1 − fb·e^(−jωD))
      fb = 0, mix ½: |cos(ωD/2)| — notches at (2k + 1)·fs/(2D), the comb's teeth; feedback deepens and sharpens them
      (fb > 0: peaks at k·fs/D; fb < 0: the teeth move half a step)
      Bounded: |e^(−jωD)·L(ω)| ≤ 1 for the interpolating line L, so with |fb| < 1 the loop never gains, whatever D does
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `delay` | delay | ms 0.05 … 10 (log) | 1 |
| `depth` | depth | ms 0 … 10 | 3 |
| `rate` | rate | Hz 0.01 … 10 (log) | 0.25 |
| `feedback` | fb | −0.95 … 0.95 | 0.5 |
| `stereo` | offset·360 | degrees 0 … 180 | 90 |
| `mix` | mix | 0 … 1 | 0.5 |

Still at 1 ms, a sine at 500, 1500 and 2500 Hz cancels to the float floor; with feedback 0.7 and mix 0.6 every
frequency is (FL4) to 0.0000 dB (`Flanger_is_a_comb_where_it_stands`); the sweep is (FL1) to 3e−10
(`Flanger_sweeps_its_delay`); at feedback ±0.95, swept fast through its shortest delays, a 0.25 noise peaks at 1.25
(`Flanger_fed_back_hard_stays_bounded`). (FL1)–(FL3) are `Flanger::process`.

## Math — `Imager.cpp` (REQ-fx-imager-1)

Wider or narrower, and mono below a frequency. **Composed of:** library `Biquad`s (Butterworth sections, two to a
Linkwitz-Riley filter — the multiband's crossover, (MB1)–(MB2)) on the mid and side of each stereo pair.

```
(IM1) Mid and side:  m = (L + R)/2,  s = (L − R)/2
(IM2) Mono below f (on):  s ← HP_f(HP_f(s))          — a Linkwitz-Riley high-pass: |H|² of one Butterworth section
                          m ← LP_f(LP_f(m)) + HP_f(HP_f(m))   — the matching all-pass (|·| = 1), so above f the mid
                          and the side keep the same phase and the image stays where it was
(IM3) Width:  s ← w·s,   w = width / 100   (0: mono; 1: as it is; 2: the side doubled)
(IM4) L = m + s,  R = m − s;   width 100 % with mono off: the input, to the bit (not recomputed)
```

| parameter | symbol | unit / range | default |
|---|---|---|---|
| `width` | w·100 | % 0 … 200 | 100 |
| `mono` | — | off · on | off |
| `frequency` | f | Hz 40 … 500 (log) | 120 |

A 50 Hz tone in the left alone, mono below 120 Hz: its side −30.68 dB (two sections' |H|², exactly), its mid
whole; at 3 kHz the side kept and a hard-left tone still hard left (the right −118 dB)
(`Imager_mono_below_its_frequency`). Each stereo pair (0, 1), (2, 3) … runs on the Biquads' own channel = its index,
within the configured channel count; a lone last channel passes untouched. (IM1)–(IM4) are `Imager::process`.
