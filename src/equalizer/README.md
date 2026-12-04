# equalizer/ — filters

| class | what | requirement |
|---|---|---|
| `LowPassFilter`, `HighPassFilter` | one-pole smoothing filters (the existing ones; tone controls inside effects) | — |
| `Biquad` | one RBJ second-order section: LP, HP, BP, notch, peak, low/high shelf | REQ-eq-1 |
| `ParametricEQ` | seven switchable Biquad bands in series | REQ-eq-2 |
| `StateVariableFilter` | resonant TPT 2-pole: LP/BP/HP/notch from one state, sweepable per sample | REQ-svf-1, REQ-svf-2 |

**Why both a Biquad and an SVF.** The Biquad is the right primitive for a static EQ band: every
cookbook shape (shelves and peaks included) from five coefficients. It is the wrong primitive for a
synth filter swept by an envelope every sample: direct forms misbehave when coefficients move fast,
and a Biquad gives one response per state. The SVF is the opposite — three responses from one state
and stable under per-sample modulation — but has no shelf or peak. Neither composes the other.

## Math

### Biquad (REQ-eq-1) — `Biquad::design`, `Biquad::magnitudeDb`, `Biquad::process`

RBJ "Audio EQ Cookbook" (R. Bristow-Johnson). Inputs: `f0` (Hz, clamped to [10, 0.49·fs]), `Q`
(clamped to [0.1, 40]), `gain` (dB), `fs`.

```
(B1)  w0    = 2π·f0/fs        cw = cos w0        sw = sin w0
(B2)  α     = sw / (2Q)
(B3)  A     = 10^(gain/40)                      ; amplitude, so a peak of `gain` dB is A² in power

(B4)  LowPass    b = [(1−cw)/2, 1−cw, (1−cw)/2]              a = [1+α, −2cw, 1−α]
      HighPass   b = [(1+cw)/2, −(1+cw), (1+cw)/2]           a = [1+α, −2cw, 1−α]
(B5)  BandPass   b = [α, 0, −α]                               a = [1+α, −2cw, 1−α]   ; 0 dB at f0
      Notch      b = [1, −2cw, 1]                             a = [1+α, −2cw, 1−α]
(B6)  Peak       b = [1+αA, −2cw, 1−αA]                       a = [1+α/A, −2cw, 1−α/A]
(B7)  LowShelf   b = [A((A+1)−(A−1)cw+2√Aα), 2A((A−1)−(A+1)cw), A((A+1)−(A−1)cw−2√Aα)]
                 a = [(A+1)+(A−1)cw+2√Aα, −2((A−1)+(A+1)cw), (A+1)+(A−1)cw−2√Aα]
      HighShelf  b = [A((A+1)+(A−1)cw+2√Aα), −2A((A−1)+(A+1)cw), A((A+1)+(A−1)cw−2√Aα)]
                 a = [(A+1)−(A−1)cw+2√Aα, 2((A−1)−(A+1)cw), (A+1)−(A−1)cw−2√Aα]
(B8)  normalise: every coefficient ÷ a0, so a0 = 1 in what is stored

(B9)  |H(e^{jω})|² = |b0 + b1 e^{−jω} + b2 e^{−2jω}|² / |1 + a1 e^{−jω} + a2 e^{−2jω}|²,  ω = 2π f/fs

(B10) transposed direct form II, per channel:
        y  = b0·x + z1
        z1 = b1·x − a1·y + z2
        z2 = b2·x − a2·y
```

The shelves use `Q` directly in (B2) (Q = 0.7071 is the cookbook's shelf slope S = 1). With
`gain = 0` dB, A = 1 makes (B6) and (B7) the identity (b = a) — which is why a fresh EQ is
transparent. `frequency`, `Q` and `gain` are smoothed properties, so `update()` re-runs (B1)–(B8)
on each sample of a ramp; a frequency step therefore moves in `bufferSize` samples instead of
clicking (measured: worst sample step 0.034 vs 0.55 un-smoothed — `Biquad_frequency_change_…`).

### ParametricEQ (REQ-eq-2) — composition, no new math

A serial `Block` of seven Biquads: `LowCut` (HighPass 30 Hz, off), `LowShelf` (100 Hz), `Peak1..3`
(250 Hz, 1 kHz, 4 kHz, Q 1), `HighShelf` (8 kHz), `HighCut` (LowPass 18 kHz, off). Cascaded sections
multiply, so `magnitudeDbAt(f) = Σ enabled bands' (B9) in dB`.

### StateVariableFilter (REQ-svf-1, REQ-svf-2) — `StateVariableFilter::run`, `qFor`

Zavalishin's topology-preserving transform of the analog SVF, in Andrew Simper's (Cytomic) solved
form. Analog prototype: `H_LP(s) = 1/(s² + k s + 1)` at a normalised cutoff, `k = 1/Q`.

```
(S1)  g  = tan(π·fc/fs)          ; prewarped integrator gain; fc clamped to [10, 0.45·fs]
(S2)  a1 = 1/(1 + g(g + k))     a2 = g·a1     a3 = g·a2
(S3)  v3 = x − ic2
      v1 = a1·ic1 + a2·v3                  ; band-pass
      v2 = ic2 + a2·ic1 + a3·v3            ; low-pass
      ic1 ← 2·v1 − ic1     ic2 ← 2·v2 − ic2   ; trapezoidal integrator states, per channel
(S4)  LP = v2    BP = v1    HP = x − k·v1 − v2    Notch = x − k·v1
(S5)  Q(r) = 0.7071 · 2^(5.5·r),  r ∈ [0,1]   ; 0.707 (Butterworth, no peak) … 32 ; k = 1/Q
(S6)  digital response = the analog one at  ω_a = tan(π f/fs)/tan(π fc/fs)   (bilinear, prewarped)
        |H_LP|² = 1 / ((1 − ω_a²)² + (k·ω_a)²)        ; peak at fc = Q, i.e. 20·log10 Q dB
```

The band output's peak gain is `Q` (= `1/k`), not 0 dB: `k·v1` is the normalised band-pass, so a
user who wants a constant-peak band-pass multiplies by `k`. (S5) is exponential so equal knob travel
is an equal ratio of Q; the top (Q = 32) rings but is stable for any `k > 0` — a full-scale impulse
at r = 1 decays below 1e-6 within two seconds (`SVF_resonance_peaks_and_stays_stable_at_full`).
`tick(x, ch, fc)` runs (S1)–(S4) with a caller-supplied cutoff and no property smoothing: the
modulator (an envelope, an LFO) is the smoothing. Its `k` comes from the resonance's TARGET (the value written
last), re-derived only when that changes — the smoothed value only moves on the block path, so reading it left a
resonance set after construction unheard (REQ-svf-2 amended, Solaris D-4).

**Verified against the formulas, not against itself:** `tests/run_integration.py`
`parametric_eq_matches_rbj` recomputes (B1)–(B9) in Python and matches the rendered gain at five
frequencies to 0.000 dB; `svf_matches_bilinear_prototype` computes (S6) in Python and matches at
four frequencies to 0.042 dB.

### Prism (REQ-prism-1…7) — `Prism::process`, `runIir`, `design`, `block`, `SpectrumTap::read`

An equaliser of up to 24 bands, each hearing the whole signal, its mid or its side; worked as IIR or as FIR. **Mostly a
composition:** a band is a `Biquad` (B1)–(B10), and the FIR kernel is those biquads' own magnitudes (B9). `ParametricEQ`
was not enough: its seven bands are fixed in number and in shape, it has no mid/side, and a `Block` of one-channel
processors cannot say "this band hears L + R". What is new is (P1), (P5) and (P6)–(P12).

```
(P1)  the matrix:  M = (L + R)/2,  S = (L − R)/2;  after the bands  L = (M + S)·g,  R = (M − S)·g     (`process`)
      g the output gain, 10^(dB/20), gliding by (P5). A stereo band is the same filter on M and on S — which is the
      same filter on L and on R.
(P2)  a band:  its shape's biquad at its frequency, Q and gain —
      bell → Peak, low shelf → LowShelf, high shelf → HighShelf, low cut → HighPass, high cut → LowPass, notch → Notch
      |H_b(f)| by (B9)                                                                              (`bandDb`)
(P3)  the curve of a path p ∈ {mid, side}:  C_p(f) = Σ (B9) in dB over the bands that are ON and hear p
      (stereo: both; mid: the mid; side: the side)                                                  (`responseDb`)
(P4)  IIR:  each path through its bands' biquads in series, (B10) — exactly C_p; no latency       (`runIir`)
(P5)  a band coming or going (switched, or its "hears" changed) is mixed in, never stepped:
        x ← x + a·(H_b(x) − x),   a ← a + (a* − a)·(1 − e^(−1/(τ·fs))),   τ = 10 ms,  a* ∈ {0, 1}
      at a = 0 the biquad's memory is cleared, so it comes back clean. A band's frequency, Q and gain glide inside
      its Biquad (its smoothed properties). τ is empirical: no click, and a switch still feels like one.
      Before the first sample is heard nothing fades or glides: a render starts where it is set.

(P6)  FIR: a kernel of N taps per path;  N = 4096 at fs ≤ 50 kHz, doubled per doubling of the rate (8192 ≤ 100 kHz,
      16384 above), so its resolution fs/N stays ≈ 11.7 Hz.                                         (`ensureRate`)
      A_p[k] = Π_b |H_b(f_k)|,  f_k = k·fs/N,  k = 0 … N/2 — (B9) with its squares multiplied out, so only cos ω_k and
      cos 2ω_k (tabled) are needed:
        |H|² = (b0² + b1² + b2² + 2(b0b1 + b1b2)cos ω + 2 b0b2 cos 2ω) / (1 + a1² + a2² + 2(a1 + a1a2)cos ω + 2 a2 cos 2ω)
(P7)  h₀ = IFFT_N(A, mirrored, zero phase) — real and even;  h[n] = h₀[(n − N/2) mod N] · w[n],
      w[n] = ½ − ½cos(2πn/N) (Hann), n = 0 … N − 1                                                  (`design`)
      h is symmetric about N/2: a LINEAR phase, a pure delay of N/2 at every frequency. With no band on, A = 1,
      h₀ = δ and h is exactly that delay. The window smooths A over ≈ ±2 bins (±23 Hz): the cost of a kernel that
      ends. Measured, against C_p: 0.007 dB at 200 Hz and above, 0.10 dB around a 120 Hz low cut.
(P8)  run as a uniformly partitioned convolution: B = N/8, the kernel in P = 8 blocks, each zero-padded to 2B and
      transformed once, H_j = FFT_2B(h[jB … (j+1)B), 0 …);  every B samples
        X_t = FFT_2B(the previous block, this block)
        y_t = the LAST B samples of IFFT_2B( Σ_{j<P} X_{t−j} · H_j )                                (`block`)
      — the same samples as the direct convolution x ∗ h, for a small fraction of its N multiplies a sample.
(P9)  a changed curve: at the next block the new kernel is designed, that block is computed with BOTH, and
        y = y_old + (y_new − y_old)·(i + 1)/B,  i = 0 … B − 1
      then the new one is the kernel. So a band moved by a formula at control rate is redesigned once a block
      (10.7 ms at 48 kHz) and never steps.
(P10) latency:  N/2 + B samples as FIR (the kernel's centre and the block being gathered): 2560 at 48 kHz, 53.3 ms;
      0 as IIR. A host compensates it (REQ-device-8).                                               (`latency`)
(P11) a side that has been silent for the whole kernel (P + 1 blocks) is not transformed: silence in, silence out.
      When no band hears only the mid or only the side, the two paths share one kernel.

(P12) the analyser: the last W = 4096 samples of the OUTPUT's mid, Hann-windowed, FFT_W;
        level(k) = |X[k]| · 4/W  — a full-scale sine reads 0 dB (2/W for one side, 2 for the window's gain of ½)
      read at `points` frequencies f_i = 20 · 1000^(i/(points−1)) Hz: the strongest bin a point covers, or — where a
      point is narrower than a bin — the two bins it lies between, by its place.                    (`spectrum`)
      (`SpectrumTap::read`.) The ring's samples are atomics: one thread writes, any other reads; a device hands the
      tap out shared, so a host that holds it never reads freed memory.
```

| parameter (registry `prism`) | symbol | range | default | setter |
|---|---|---|---|---|
| `mode` | — | iir · fir | iir | `setMode` |
| `gain` | g | −24 … 24 dB | 0 | `setOutputDb` |
| `bandN.on` (N = 1 … 24) | a* | off · on | off | `setOn` |
| `bandN.shape` | (P2) | bell · lowshelf · highshelf · lowcut · highcut · notch | bell | `setShape` |
| `bandN.freq` | f0 | 20 … 20000 Hz (log) | 1000 | `setFrequency` |
| `bandN.gain` | gain | −24 … 24 dB | 0 | `setGainDb` (bell and shelves) |
| `bandN.q` | Q | 0.1 … 18 (log) | 0.7071 | `setQ` |
| `bandN.hears` | p | stereo · mid · side | stereo | `setHears` |

"Add a band" in a host is `bandN.on` of the first band that is off: the parameter list is fixed (a plugin host stores
its ids), the bands in use are not. A mode is chosen, not swept: a change clears the memory, and the first choice of
FIR allocates its tables (about 1 MB — a Prism left as IIR never holds them).

**Measured:** `unittest/prismTests.cpp` — no band: the input to 1e−15; each of the six shapes with a sine against (B9)
to 0.01 dB; the first samples of a render against a `Biquad` at the same settings; a mid band leaves the side at 0 dB and
the reverse; a switched band one τ later at 1 − e⁻¹; the FIR impulse response symmetric about (P10) to 1e−12 and its
curve against (P3); a change cross-faded with no step over the sine's own slope; the analyser's reading of a sine; as a
device: the same samples however a host cuts time in both modes, nothing allocated while a band moves.
`tests/run_integration.py` `check_prism_curve`: an impulse in the left channel alone, the mid's and the side's curves
from the two channels against (B1)–(B9) worked out in Python — IIR within 0.006 dB, FIR within 0.007 dB, the FIR's
response centred on sample 2560.
