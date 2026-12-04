# space/ — a sound placed in a room (TruePosition)

`TruePosition` is the JUCE plugin **True Position** (kpnn0100, 2023 — github.com/kpnn0100/TruePosition) on this
library's 1.0 primitives (REQ-trueposition-1…6). One mono source in a box-shaped room is heard by two ears at its
centre: straight from where it is, from its six first-order images in the walls, and through the reverb.

The original's DSP was `src/spatial/` (`RoomSimulation`, `PositionSimulator`, `Positioner`) — legacy, excluded from
the build (pre-1.0 mono `process`, hard-wired stereo, see `src/spatial/README.md`). Its MODEL is kept here, equation
for equation; its plumbing is not. It is a **composition**: the paths are reads of one `Delay` line (DL2, linear
interpolation), the head shadow and the cuts are `Biquad`s (RBJ), the tail is `Reverb`. What is new is the geometry
that sets them — no existing module places a source.

As a device: registry type `trueposition` (an Effect), `TruePositionDevice` in `src/device/DeviceRegistry.cpp`.

## Math — `TruePosition.cpp`

```
(T1) the room L = (Lx, Ly, Lz) m; the listener at its centre P = L / 2; the ears on the x axis either side of it:
     E₀ = P − (e/2, 0, 0) (left), E₁ = P + (e/2, 0, 0) (right), e = 0.20 m                          (`update`)
(T2) the source S = (p + 1) · L / 2 per axis, p ∈ [−1, 1]³: −1 the wall at 0, +1 the wall at L          (`update`)
(T3) the paths k = 0 … 6: k = 0 the source itself; k = 1 … 6 its image in each wall, axis a = ⌊(k − 1)/2⌋:
     S'ₐ = −Sₐ (the wall at 0, k odd)   or   S'ₐ = 2Lₐ − Sₐ (the wall at Lₐ, k even), the other axes as S   (`update`)
(T4) each path k to each ear c:  d = clamp(|S_k − E_c|, d_min, d_max)          d_min = 0.1 m, d_max = 159 m
     its delay  D = d / c_s · fs  samples   (c_s = 343 m/s)                     read as x[n − D] by (DL2)
     its gain   g = 1 / d          (the inverse-distance law, 1 at 1 m)
(T5) its head shadow — where the path comes from on the XZ plane, seen from the ear:
     θ = atan2(z_S − z_E, x_S − x_E)  in degrees, [0, 360)
     r = 1 − |wrap₁₈₀(θ − θ_c)| / 180      θ₀ = 150° (left ear), θ₁ = 180° − 150° = 30° (right ear)
     ρ = ρ_min + (ρ_max − ρ_min) · r        ρ_min = 0.5, ρ_max = 1
     y = ½ · (ρ · u + 2(1 − ρ) · LP₅₀₀(u))   u = g · x[n − D];   LP₅₀₀ a Butterworth low-pass (Q = 1/√2) at 500 Hz
(T6) keep gain: o = 1 / max(g₀,₀, g₀,₁) (the louder ear's DIRECT path at unity) when on, else o = 1
(T7) the reflections: w_c = HP_low( LP_high( Σ_{k=1…6} y_{k,c} ) )     both Butterworth, Q = 1/√2
(T8) the reverb's size: (D_max + (D_max − D_min)) / fs, in ms, over the reflections' delays, clamped to [10, 300] ms;
     its decay, low cut and high cut the parameters; fed x itself (the source, undelayed), fully wet
(T9) each ear:  out_c = o · (dry · y_{0,c} + wet · w_c + reverb · R_c(x))                              (`process`)
(T10) a path's D, g and ρ glide to their targets:  v ← v + (v* − v) · (1 − e^(−1/(τ·fs))),  τ = 20 ms — a moved
     source's delays bend (a Doppler shift), never step. Before the first sample is heard nothing glides: a render
     starts where it is set.
(T11) as a device: the input's channels averaged into x; the two ears out to channels 0 and 1 (more channels: their
     average; one channel: their average)
```

| parameter (registry `trueposition`) | symbol | range | default | setter |
|---|---|---|---|---|
| `room.x` `room.y` `room.z` | L | 1 … 40 m | 2 | `setRoomSize` |
| `source.x` `source.y` `source.z` | p | −1 … 1 | 0.6 | `setSourcePosition` |
| `mix.dry` | dry | 0 … 1 | 1 | `setDry` |
| `mix.wet` | wet | 0 … 1 | 0.5 | `setWet` |
| `reverb.mix` | reverb | 0 … 1 | 0.5 | `setReverb` |
| `reverb.decay` | — (the reverb's RT60) | 1000 … 6000 ms | 1000 | `setDecayMs` |
| `cut.low` | HP_low | 20 … 10000 Hz (log) | 200 | `setLowCut` (the reflections and the reverb) |
| `cut.high` | LP_high | 10000 … 20000 Hz (log) | 19000 | `setHighCut` (likewise) |
| `keepgain` | o | off · on | off | `setKeepGain` |

The ranges and defaults are the original plugin's (`PluginProcessor.cpp`, its `AudioProcessorValueTreeState`).

### Where the port differs from the original, and why

- **(T5) the right ear.** The original's `degreeToRatio` assigned `degree = 180 − MAX_RATIO_DEGREE` for the right ear —
  writing over the angle with a constant, so the right ear's shadow never moved. Here θ₁ = 180° − 150°, the left
  ear's mirror: what the constant evidently meant. (Guarded by `TruePosition_head_shadow_faces_each_ear_its_way`.)
- **(T5) the ½ is kept.** The original's shadow is two parallel branches in a `Block` that AVERAGED them by default.
  Kept, so the same knobs give the same levels. Its consequence, kept too and worth knowing: at DC the branch sum is
  ½(2 − ρ), so the shadowed ear is LOUDER below 500 Hz and quieter above it.
- **(T3) image sources, not a mirrored listener.** The original mirrored the listener across each wall; the distance
  is the same, but its mirrored ears were not mirrored. Here the source is imaged and the ears stay where they are.
- **(T8) every reflection.** The original reset its min/max delay inside the loop, so the reverb's size came from the
  LAST reflection alone; here from all six.
- **(T4) d_min, d_max.** The original's gain was 1/d with d = 0 alone special-cased (a source on the ear: unbounded);
  here no path is shorter than 10 cm (+20 dB at most). Its delay line held 100 m; a 40 m room's farthest image is
  ~139 m away, so 160 m here.
- **(T10) the glide** replaces the original's per-buffer smoothing (its `Delay`'s `setSmoothEnable`), which depended
  on the host's buffer size; τ = 20 ms is empirical — slow enough not to click, quick enough to follow a hand.
- **(T11) the input.** The original read channel 0 only; a device on a stereo track hears both.

**Measured:** `unittest/truePositionTests.cpp` — the geometry (T1)–(T4) and (T8) to 1e−9; the shadow (T5) at its
facings, behind and between, the right ear the left's mirror; an impulse's arrival at ⌊D⌋ and its DC gain
½(2 − ρ)·g (direct, keep gain off and on); the first reflection after the direct path at the nearest image; a move's
glide one τ later at e^(−1) of the way; as a device: the same samples however a host cuts time, the left ear louder for a
source on the left above the shadow, nothing allocated while playing. `tests/run_integration.py`
`check_true_position_direct_path`: an impulse from the left wall of a 4 × 3 × 5 m room, the arrival sample and level of
each ear against the geometry worked out in Python.
