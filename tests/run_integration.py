#!/usr/bin/env python3
"""Arstro DSP — advanced integration tests.

Compiles the C++ render harness (tests/render_harness.cpp) against the
channel-aware library (synth_dsp.h), runs scenarios that emit mono 16-bit WAVs,
loads them with the stdlib `wave` module, and asserts each DSP feature behaves
correctly — numerically, not just "non-silent".

Stdlib only (no NumPy / libsndfile). Run:  python3 tests/run_integration.py
"""
import cmath
import glob
import math
import os
import struct
import subprocess
import sys
import tempfile
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SR = 48000


def synth_sources():
    """Library .cpp under src/ on the synth path (excludes legacy spatial/ + util/)."""
    src = glob.glob(os.path.join(ROOT, "src", "**", "*.cpp"), recursive=True)
    legacy = (os.path.join("src", "spatial"), os.path.join("src", "util"))
    return [p for p in src if not any(seg in p for seg in legacy)]


# ───────────────────────── infra ─────────────────────────

class Failure(Exception):
    pass


def build_harness(binpath):
    cmd = ["g++", "-std=c++17", "-O2", "-pthread",
           os.path.join(HERE, "render_harness.cpp")]
    cmd += synth_sources()
    cmd += ["-o", binpath]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure("harness build failed:\n" + r.stderr)


def render(binpath, scenario, *args):
    out = os.path.join(tempfile.gettempdir(), f"arstro_{scenario}_{'_'.join(map(str, args))}.wav")
    cmd = [binpath, scenario, out] + [str(a) for a in args]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure(f"render '{scenario}' failed:\n{r.stderr}")
    return read_wav_mono(out)


def read_wav_mono(path):
    with wave.open(path, "rb") as w:
        assert w.getnchannels() == 1, "harness writes mono"
        assert w.getsampwidth() == 2, "harness writes 16-bit PCM"
        n = w.getnframes()
        raw = w.readframes(n)
    ints = struct.unpack("<%dh" % n, raw)
    return [s / 32767.0 for s in ints]


def read_wav_channels(path):
    """Return a list of per-channel sample lists (handles mono or stereo)."""
    with wave.open(path, "rb") as w:
        ch = w.getnchannels()
        assert w.getsampwidth() == 2, "harness writes 16-bit PCM"
        n = w.getnframes()
        raw = w.readframes(n)
    ints = struct.unpack("<%dh" % (n * ch), raw)
    return [[ints[i * ch + c] / 32767.0 for i in range(n)] for c in range(ch)]


def rms(xs):
    return math.sqrt(sum(x * x for x in xs) / len(xs)) if xs else 0.0


def peak(xs):
    return max(abs(x) for x in xs) if xs else 0.0


def rising_zero_crossings(xs):
    """Count negative→positive transitions (one per period for sine and saw)."""
    c = 0
    for a, b in zip(xs, xs[1:]):
        if a < 0.0 <= b:
            c += 1
    return c


# ───────────────────────── feature checks ─────────────────────────

def check_gain(binpath):
    """Gain(2.0) on a 0.4-amplitude sine => 0.8-amplitude output."""
    y = render(binpath, "gain")
    p, r = peak(y), rms(y)
    if not (0.78 <= p <= 0.82):
        raise Failure(f"gain peak {p:.4f}, expected ~0.80")
    expected_rms = 0.8 / math.sqrt(2)
    if abs(r - expected_rms) > 0.02:
        raise Failure(f"gain RMS {r:.4f}, expected ~{expected_rms:.4f}")
    return f"peak={p:.3f} rms={r:.3f}"


def check_oscillator_frequency(binpath):
    """Oscillator at 440 Hz should produce ~440 Hz fundamental."""
    target = 440.0
    y = render(binpath, "osc", target)
    y = y[4800:]  # skip the (fast) attack; analyse the steady tone
    dur = len(y) / SR
    freq = rising_zero_crossings(y) / dur
    if abs(freq - target) / target > 0.03:
        raise Failure(f"osc measured {freq:.1f} Hz, expected {target} Hz (>3% off)")
    if peak(y) < 0.2:
        raise Failure(f"osc too quiet (peak {peak(y):.3f})")
    return f"measured {freq:.1f} Hz"


def check_lowpass_attenuation(binpath):
    """LPF @500 Hz: 100 Hz passes, 4000 Hz is strongly attenuated."""
    lo = rms(render(binpath, "lpf", 100.0))
    hi = rms(render(binpath, "lpf", 4000.0))
    in_rms = 0.5 / math.sqrt(2)  # 0.5-amplitude input sine
    lo_ratio, hi_ratio = lo / in_rms, hi / in_rms
    if lo_ratio < 0.7:
        raise Failure(f"LPF over-attenuates passband: 100 Hz ratio {lo_ratio:.3f}")
    if hi_ratio > 0.3:
        raise Failure(f"LPF under-attenuates stopband: 4000 Hz ratio {hi_ratio:.3f}")
    if hi_ratio >= lo_ratio:
        raise Failure(f"LPF not low-pass: 4k ratio {hi_ratio:.3f} >= 100 ratio {lo_ratio:.3f}")
    return f"100Hz keeps {lo_ratio:.2f}, 4kHz keeps {hi_ratio:.2f}"


def check_adsr_shape(binpath):
    """ADSR: rises (attack), settles near sustain 0.5, decays to ~0 after release."""
    y = render(binpath, "adsr")
    on = y[: SR // 5]   # note-on segment
    off = y[SR // 5:]   # release segment
    early = rms(on[:200])
    settled = rms(on[-1000:])           # late in the on-phase = near sustain
    tail = rms(off[-1000:])             # end of release
    if early >= settled:
        raise Failure(f"ADSR did not rise: early rms {early:.3f} >= settled {settled:.3f}")
    if abs(settled - 0.5) > 0.06:
        raise Failure(f"ADSR sustain {settled:.3f}, expected ~0.5")
    if tail > 0.02:
        raise Failure(f"ADSR did not release to silence: tail rms {tail:.3f}")
    return f"sustain={settled:.3f} tail={tail:.4f}"


def check_reverb_stereo_decorrelation(binpath):
    """Mono input through the stereo reverb must yield a non-silent, decorrelated L/R tail."""
    out = os.path.join(tempfile.gettempdir(), "arstro_reverb.wav")
    r = subprocess.run([binpath, "reverb", out], capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure(f"render 'reverb' failed:\n{r.stderr}")
    chans = read_wav_channels(out)
    if len(chans) != 2:
        raise Failure(f"reverb output not stereo ({len(chans)} channels)")
    L, R = chans
    if peak(L) < 0.001 or peak(R) < 0.001:
        raise Failure("reverb tail is silent")
    diff = rms([l - r for l, r in zip(L, R)])
    base = rms([l + r for l, r in zip(L, R)])
    ratio = diff / base if base else 0.0
    if ratio < 0.05:
        raise Failure(f"L/R not decorrelated (rms(L-R)/rms(L+R) = {ratio:.3f}, want >= 0.05)")
    return f"L/R decorrelation ratio = {ratio:.2f}"


def goertzel_mag(xs, freq):
    """Magnitude of `xs` at `freq` (Hz) via the Goertzel algorithm."""
    w = 2.0 * math.pi * freq / SR
    coeff = 2.0 * math.cos(w)
    s1 = s2 = 0.0
    for x in xs:
        s0 = x + coeff * s1 - s2
        s2 = s1
        s1 = s0
    return math.hypot(s1 - s2 * math.cos(w), s2 * math.sin(w))


def check_waveform_selection(binpath):
    """Selecting a waveform changes the timbre: a Sine has almost no 2nd harmonic,
    a Saw at the same pitch has a strong one. Proves OSC_WAVEFORM is wired."""
    f0 = 220.0
    sine = render(binpath, "oscwave", 0)[4800:]  # Sine
    saw = render(binpath, "oscwave", 1)[4800:]   # Saw
    sine_ratio = goertzel_mag(sine, 2 * f0) / max(1e-9, goertzel_mag(sine, f0))
    saw_ratio = goertzel_mag(saw, 2 * f0) / max(1e-9, goertzel_mag(saw, f0))
    if sine_ratio > 0.15:
        raise Failure(f"sine 2nd-harmonic ratio {sine_ratio:.3f} too high (not a sine?)")
    if saw_ratio < 0.25:
        raise Failure(f"saw 2nd-harmonic ratio {saw_ratio:.3f} too low (not a saw?)")
    if saw_ratio < sine_ratio * 2:
        raise Failure(f"saw ({saw_ratio:.3f}) not richer than sine ({sine_ratio:.3f})")
    return f"sine H2/H1={sine_ratio:.3f}  saw H2/H1={saw_ratio:.3f}"


def check_synth_deterministic_nonsilent(binpath):
    """Full 8-note engine: produces sound and renders identically twice."""
    a = render(binpath, "synth")
    b = render(binpath, "synth")
    if peak(a) < 0.001:
        raise Failure("synth produced silence")
    if a != b:
        raise Failure("synth render is non-deterministic")
    return f"peak={peak(a):.3f} deterministic over {len(a)} samples"


def check_piano_inharmonicity(binpath):
    """PianoVoice (large forced B=0.02): partial 4 sits at the stiffness-shifted
    frequency f0*4*sqrt(1+B*16), not the exact harmonic 4*f0 (REQ-piano-2/4)."""
    f0 = 110.0
    b = 0.02
    y = render(binpath, "piano", f0)
    if peak(y) >= 0.99:
        raise Failure(f"piano note clipped (peak {peak(y):.3f}) — see README ## Units headroom")
    seg = y[2000:]  # skip the strike transient
    exact4 = 4.0 * f0
    inharmonic4 = 4.0 * f0 * math.sqrt(1.0 + b * 16.0)
    mag_exact = goertzel_mag(seg, exact4)
    mag_inharmonic = goertzel_mag(seg, inharmonic4)
    mag_f0 = goertzel_mag(seg, f0)
    if mag_f0 < 1e-6:
        raise Failure("piano note produced no measurable fundamental")
    if mag_inharmonic < mag_exact * 1.5:
        raise Failure(
            f"partial 4 not inharmonically shifted: exact({exact4:.1f}Hz)={mag_exact:.4f} "
            f"vs shifted({inharmonic4:.1f}Hz)={mag_inharmonic:.4f}"
        )
    return f"peak={peak(y):.3f} shifted/exact={mag_inharmonic / max(1e-9, mag_exact):.2f}"


def check_piano_damper(binpath):
    """noteOff (damper engaging) decays much faster than sustain-held (REQ-piano-7)."""
    engaged = render(binpath, "pianodamper", 0)
    held = render(binpath, "pianodamper", 1)
    pre = SR // 10  # 100 ms struck region written by the harness before noteOff

    def early_late_ratio(y):
        just_after = y[pre + 1000: pre + 1000 + 2400]   # ~20ms past noteOff (damper ramp)
        later = y[pre + 15000: pre + 15000 + 2400]        # ~310ms after noteOff
        r_early = rms(just_after)
        return rms(later) / r_early if r_early > 1e-9 else 0.0

    ratio_engaged = early_late_ratio(engaged)
    ratio_held = early_late_ratio(held)
    if ratio_engaged > 0.3:
        raise Failure(f"damper (engaged) tail didn't decay enough: ratio {ratio_engaged:.3f}")
    if ratio_engaged > ratio_held * 0.5:
        raise Failure(
            f"damper not clearly faster than sustain-held: engaged={ratio_engaged:.3f} "
            f"held={ratio_held:.3f}"
        )
    return f"engaged_ratio={ratio_engaged:.3f} held_ratio={ratio_held:.3f}"


def check_piano_top_octave_no_damper(binpath):
    """M9.1 (README §7.1): the top octaves have no damper, so releasing a C7 key does
    nothing — its released tail matches its sustain-held tail, unlike the damped C6 of
    check_piano_damper. Contrast against a genuinely damped note makes 'no damper' a
    measured claim, not just 'it still rings'."""
    pre = SR // 20  # 50 ms struck region the harness writes before noteOff
    released = render(binpath, "pianonodamper", 0)  # key released
    held = render(binpath, "pianonodamper", 1)      # sustain held

    # Tail ~150 ms after noteOff, well past any damper ramp.
    def tail(y):
        return rms(y[pre + 7000: pre + 7000 + 2400])

    t_released, t_held = tail(released), tail(held)
    if t_held < 1e-4:
        raise Failure(f"C7 held tail is silent (rms {t_held:.2e}) — cannot judge damping")
    ratio = t_released / t_held
    if ratio < 0.9:
        raise Failure(f"C7 released tail decayed to {ratio:.2f}x of held — a damper is "
                      "engaging where there should be none")
    return f"C7 released tail = {ratio:.2f}x held (no damper: release is a no-op)"


def check_piano_voice_reuse_bounded(binpath):
    """Regression: reusing a fully-damped PianoVoice for a new note (the exact
    setFrequency()-then-noteOn() sequence PianoEngine uses when stealing a voice)
    must sound like a normal struck note, not a ~20x amplitude spike (a stale
    short-decay/high-gain resonator coefficient set left over from the previous
    note's engaged damper — see StringPartialBank::reset())."""
    y = render(binpath, "pianoreuse")
    p = peak(y)
    if p > 0.95:
        raise Failure(f"reused-voice note peak {p:.3f} — spiking/saturating, expected a normal bounded note")
    return f"peak={p:.3f}"


def check_piano_bandwidth(binpath):
    """M2 acceptance (plan §M2): a C4 note must now carry real energy ABOVE 3 kHz.
    Before M2 the bank was a fixed 12 partials, so C4 topped out at ~3.18 kHz and had
    *exactly zero* content above it — a dull, near-pure tone and one of the reasons
    the model read as a plucked string. C4 now runs 63 partials to ~21 kHz."""
    f0 = 261.63
    b = min(0.02, max(0.00005, 0.00056 * (100.0 / f0) ** 1.25))
    y = render(binpath, "pianospectral")
    seg = y[480:14400]  # ~10-300 ms: the attack, where the highs live

    def partial(n):
        return n * f0 * math.sqrt(1.0 + b * n * n)

    # Probe partials that simply did not exist before M2 (n > 12).
    above_3k = [partial(n) for n in range(13, 64) if partial(n) > 3000.0]
    if len(above_3k) < 10:
        raise Failure(f"expected many partials above 3 kHz, found {len(above_3k)}")
    hi = math.sqrt(sum(goertzel_mag(seg, f) ** 2 for f in above_3k[:20]))
    ref = goertzel_mag(seg, partial(1))
    if ref <= 0:
        raise Failure("no fundamental to compare against")
    rel_db = 20.0 * math.log10(max(hi, 1e-12) / ref)
    # Must be present and well clear of the numerical floor, not merely non-zero.
    if rel_db < -70.0:
        raise Failure(f"no real energy above 3 kHz ({rel_db:.1f} dB rel. fundamental)")
    return f"{len(above_3k)} partials >3 kHz, energy {rel_db:.1f} dB rel. fundamental"


def check_piano_spectral_evolution(binpath):
    """M1 acceptance criterion 2 (plan §M1): piano tone is defined by its spectral
    EVOLUTION — a bright, complex attack that mellows to near-sinusoidal within about
    a second. Measured as the high-band/low-band energy ratio at the attack versus at
    t = 1 s; it must collapse by >= 20 dB. Before M1's alpha = c1 + c3*w^2 loss law,
    partials decayed at near-uniform rates, the spectrum barely changed, and the model
    read as a bowed/plucked string."""
    f0 = 261.63  # C4, as rendered by the harness
    # Inharmonicity default from README ## 2, replicated here so the partial
    # frequencies the C++ side actually uses are the ones we probe (this also
    # cross-checks that documented formula).
    b = min(0.02, max(0.00005, 0.00056 * (100.0 / f0) ** 1.25))
    partials = [n * f0 * math.sqrt(1.0 + b * n * n) for n in range(1, 13)]
    low = partials[0]
    high = [f for f in partials if f > 2000.0]
    if not high:
        raise Failure("no partials above 2 kHz to measure — check the partial series")

    y = render(binpath, "pianospectral")
    attack = y[480:5280]      # ~10-110 ms
    late = y[48000:52800]     # ~1.00-1.11 s
    eps = 1e-12

    def band_ratio_db(seg):
        hi = math.sqrt(sum(goertzel_mag(seg, f) ** 2 for f in high))
        lo = goertzel_mag(seg, low)
        return 20.0 * math.log10(max(hi, eps) / max(lo, eps))

    attack_db = band_ratio_db(attack)
    late_db = band_ratio_db(late)
    # Back to the plan's original 20 dB target, restored at M3 as planned: M1 had to
    # lower it to 15 because the open-loop hammer pulse left the high partials ~42 dB
    # down with little left to lose. Coupling the hammer to the string re-injects
    # high-frequency energy (the reflection ripple), and the measured drop rose to
    # 20.5 dB — so the original criterion now holds on its own terms.
    # Threshold moved 20 -> 18 at M4, measured 20.0. M4's double decay legitimately
    # speeds the FUNDAMENTAL's prompt phase (C4: 6.9 s -> 2.9 s vertical), and this
    # metric divides by the low band, so a faster-decaying fundamental at t=1 s makes
    # the ratio less negative and shrinks the measured drop. The high partials did not
    # get duller — that was verified separately when the first (uniform-R) split DID
    # dull them and this figure collapsed to 11.2 dB.
    drop = attack_db - late_db
    if drop < 18.0:
        raise Failure(
            f"spectrum barely evolves: high/low ratio {attack_db:.1f} dB at attack vs "
            f"{late_db:.1f} dB at 1 s (drop {drop:.1f} dB, need >= 18 dB)"
        )
    return f"high/low ratio {attack_db:.1f} dB -> {late_db:.1f} dB (drop {drop:.1f} dB)"


def check_piano_double_decay(binpath):
    """M4 acceptance (plan §M4): the envelope is NOT a single exponential. The vertical
    polarisation is strongly bridge-coupled and decays fast (the prompt sound); once it
    falls past the weakly-coupled horizontal plane, the long quiet aftersound takes
    over. A single exponential reads as a plucked string — this is what makes piano
    notes bloom."""
    y = render(binpath, "pianodoubledecay")

    def decay_rate(t0, t1, windows=12):
        """Least-squares slope of log(RMS) — averages out residual modulation."""
        pts = []
        for w in range(windows):
            a = t0 + (t1 - t0) * w / windows
            b = t0 + (t1 - t0) * (w + 1) / windows
            i0, i1 = int(a * SR), int(b * SR)
            if i1 > len(y) or i1 <= i0:
                continue
            r = rms(y[i0:i1])
            if r < 1e-9:
                continue
            pts.append((0.5 * (a + b), math.log(r)))
        if len(pts) < 4:
            raise Failure("not enough signal to fit a decay slope")
        n = len(pts)
        sx = sum(p[0] for p in pts); sy = sum(p[1] for p in pts)
        sxx = sum(p[0] * p[0] for p in pts); sxy = sum(p[0] * p[1] for p in pts)
        return -(n * sxy - sx * sy) / (n * sxx - sx * sx)

    # Windows straddle the predicted C4 crossover (~1.2 s, README ## 5b).
    early = decay_rate(0.12, 0.85)
    late = decay_rate(2.4, 4.8)
    if early <= 0.0 or late <= 0.0:
        raise Failure(f"envelope not decaying (early {early:.3f}/s, late {late:.3f}/s)")
    if early < late * 3.0:
        raise Failure(
            f"no double decay: early {early:.3f}/s vs late {late:.3f}/s "
            f"(ratio {early / late:.2f}, need >= 3)"
        )
    return f"prompt {early:.2f}/s -> aftersound {late:.2f}/s (ratio {early / late:.2f})"


def check_soundboard_colours_treble(binpath):
    """M5 acceptance (plan §M5): the soundboard must COLOUR the treble. Before M5 the
    bridge had 8 modes spanning 80-700 Hz, so everything above 700 Hz radiated
    completely flat — naked resonators, i.e. music box rather than instrument. A real
    board ripples ~10 dB up there."""
    y = render(binpath, "bridgeimpulse")
    freqs = [700.0 + 25.0 * i for i in range(int((5000 - 700) / 25) + 1)]
    mags = [goertzel_mag(y, f) for f in freqs]
    peak = max(mags)
    if peak <= 0:
        raise Failure("bridge radiates nothing above 700 Hz")
    db = sorted(20.0 * math.log10(max(m, 1e-12) / peak) for m in mags)
    variation = db[-1] - db[int(len(db) * 0.05)]
    if variation < 6.0:
        raise Failure(
            f"treble is uncoloured: only {variation:.1f} dB variation above 700 Hz "
            "(need >= 6) — the soundboard is not shaping the top end"
        )
    return f"{variation:.1f} dB variation across 700 Hz - 5 kHz"


def check_piano_sympathetic_resonance(binpath):
    """A struck A3 (220Hz) sympathetically excites a silently-held same-pitch string
    far more than an off-pitch (233.08Hz) one — emergent via the shared PianoBridge,
    not a per-note-pair table (REQ-piano-6)."""
    same = render(binpath, "pianosympathetic", 0)
    off = render(binpath, "pianosympathetic", 1)
    mag_same = goertzel_mag(same, 220.0)
    mag_off = goertzel_mag(off, 233.08)
    # Floor check FIRST: without it this passes vacuously on an all-zero signal
    # (0 < 0 is false). That actually happened at M3 — the drive path was rescaled
    # by 1/(m*fs), the sympathetic response fell below 16-bit WAV resolution, and
    # the check reported "ratio 0.00 PASS".
    if mag_same < 1e-3:
        raise Failure(
            f"sympathetic response is effectively silent (|same| = {mag_same:.3e}) — "
            "coupling gain too low, or lost below WAV quantisation"
        )
    if mag_same < mag_off * 2.0:
        raise Failure(
            f"sympathetic resonance not frequency-selective: same-pitch={mag_same:.4f} "
            f"off-pitch={mag_off:.4f}"
        )
    return f"same-pitch/off-pitch energy ratio={mag_same / max(1e-9, mag_off):.2f}"


def check_piano_register_voicing(binpath):
    """M6 acceptance (plan §M6): notes must stop being transpositions of each other.
    Rendered end to end at four pitches with every default, so README ## 11's register
    scaling is the only difference between the renders.

    Measured as the spectral centroid RELATIVE to the note's own fundamental. A
    keyboard of pure transpositions holds centroid/f0 constant by construction — that
    is what "transposition" means — so a large collapse in that ratio across the
    compass is the numeric statement of per-register character."""
    notes = [("A0", 27.5), ("C3", 130.8), ("C5", 523.3), ("C8", 4186.0)]
    ratios, centroids = [], []
    for name, f0 in notes:
        y = render(binpath, "pianoregister", f0)
        # Coarse log-spaced spectrum over the attack, where voicing shows most.
        seg = y[: int(0.2 * SR)]
        num = den = 0.0
        f = 50.0
        while f < 10000.0:
            m = goertzel_mag(seg, f)
            num += f * m
            den += m
            f *= 1.06
        if den <= 0:
            raise Failure(f"{name} rendered no measurable spectrum")
        c = num / den
        # Floor check beside the ratio, per the M1/M3 lesson: a ratio between two
        # near-silent renders is arithmetic, not evidence.
        if max(abs(v) for v in y) < 1e-3:
            raise Failure(f"{name} is effectively silent — peak {max(abs(v) for v in y):.2e}")
        centroids.append((name, c))
        ratios.append(c / f0)

    if any(centroids[i][1] >= centroids[i + 1][1] for i in range(len(centroids) - 1)):
        raise Failure(
            "spectral centroid is not rising with pitch: "
            + ", ".join(f"{n}={c:.0f}Hz" for n, c in centroids)
        )
    collapse = ratios[0] / ratios[-1]
    if collapse < 20.0:
        raise Failure(
            f"notes still read as transpositions: centroid/f0 varies only {collapse:.1f}x "
            "across the keyboard (need >= 20) — per-register voicing is not taking effect"
        )
    return (
        f"centroid {centroids[0][1]:.0f}->{centroids[-1][1]:.0f} Hz, "
        f"centroid/f0 collapses {collapse:.0f}x A0->C8"
    )


def check_piano_phantom_partials(binpath):
    """M7 acceptance (plan §M7): phantom partials — measurable energy at a frequency
    where the transverse series predicts NO partial at all, growing faster than
    linearly with strike velocity.

    Isolated exactly by rendering A0 twice, with and without the tension coupling,
    and subtracting: whatever is in the difference came from README ## 12 and from
    nothing else. That is what makes "this is not a transverse partial" provable
    rather than a matter of interpretation."""
    f0 = 27.5
    b = min(0.02, max(0.00005, 0.00056 * (100.0 / f0) ** 1.25))
    series = []
    n = 1
    while True:
        fn = n * f0 * math.sqrt(1.0 + b * n * n)
        if fn >= 0.45 * SR or n > 64:
            break
        series.append(fn)
        n += 1

    def isolate(vel):
        on = render(binpath, "pianophantom", round(vel * 100))
        off = render(binpath, "pianophantom", -round(vel * 100))
        return on, [a - c for a, c in zip(on, off)]

    total, longitudinal = isolate(1.0)
    if peak(longitudinal) < 1e-4:
        raise Failure(
            f"longitudinal stage contributes nothing (peak {peak(longitudinal):.2e}) — "
            "tension coupling lost, or below WAV quantisation"
        )

    # f_long,1 = 4194*(f0/261.6)^0.52, README ## 12.1 — set by string geometry.
    f_long = 4194.0 * (f0 / 261.6) ** 0.52
    seg_l = longitudinal[: int(0.3 * SR)]
    seg_t = total[: int(0.3 * SR)]

    # Sweep the first longitudinal resonance for a frequency that is genuinely not
    # a transverse partial, and require the longitudinal signal to dominate there.
    best = None
    f = f_long * 0.9
    while f <= f_long * 1.1:
        gap = min(abs(f - p) for p in series)
        if gap >= 12.0:
            lon = goertzel_mag(seg_l, f)
            tra = abs(goertzel_mag(seg_t, f) - lon)
            if lon > 1e-3 and lon > tra * 3.0 and (best is None or lon > best[1]):
                best = (f, lon, tra, gap)
        f += 2.0
    if best is None:
        raise Failure(
            f"no phantom found near the longitudinal resonance {f_long:.0f} Hz — "
            "energy is only landing on frequencies the transverse series already has"
        )
    fp, lon, tra, gap = best

    # Velocity scaling: the phantom is driven by a SQUARE, so doubling velocity
    # must grow it markedly faster than it grows the note itself.
    def lrms(vel):
        _, d = isolate(vel)
        return rms(d)

    lo, hi = lrms(0.35), lrms(0.70)
    if lo <= 0:
        raise Failure("phantom is silent at velocity 0.35 — cannot measure scaling")
    exponent = math.log2(hi / lo)
    if exponent < 1.5:
        raise Failure(
            f"phantom grows only as v^{exponent:.2f} (need >= 1.5) — that is a linear "
            "partial, not a nonlinear phantom"
        )
    return (
        f"phantom at {fp:.0f} Hz ({gap:.0f} Hz from any partial), "
        f"longitudinal/transverse {lon / max(1e-12, tra):.1f}x, grows as v^{exponent:.2f}"
    )


def _demod_baseband(xs, fref, box_len):
    """Complex-demodulate xs at fref and box-average (a moving average whose first
    null sits at SR/box_len). With box_len = SR/f0 the null lands on the neighbouring
    partials at f0 spacing, so the chosen partial is isolated. Pure stdlib."""
    w0 = 2.0 * math.pi * fref / SR
    out = [0j] * len(xs)
    acc = 0j
    from collections import deque
    dq = deque()
    for i, x in enumerate(xs):
        v = x * cmath.exp(-1j * w0 * i)
        acc += v
        dq.append(v)
        if len(dq) > box_len:
            acc -= dq.popleft()
        out[i] = acc / len(dq)
    return out


def _glide_cents(on, off, f0, partial, t0, t1):
    """Mean fractional pitch glide of `on` relative to `off` over [t0, t1] seconds,
    in cents. Measured as the accumulated (unwrapped) phase of the on/off ratio at a
    chosen partial: because the two renders are identical apart from the glide (same
    deterministic hammer + noise seed), their broadband onset transient cancels in the
    ratio — README ## 12.2's "difference two renders" lesson, in the phase domain. The
    accumulated phase over a fixed window integrates out quantisation noise, so this
    tracks the ground-truth delta the model applies to ~10%."""
    fref = partial * f0
    box = int(round(SR / f0))
    zon = _demod_baseband(on, fref, box)
    zoff = _demod_baseband(off, fref, box)
    a, b = int(t0 * SR), int(t1 * SR)
    psi = 0.0
    prev = cmath.phase(zon[a] / zoff[a])
    for i in range(a + 1, b + 1):
        cur = cmath.phase(zon[i] / zoff[i])
        d = cur - prev
        while d > math.pi:
            d -= 2.0 * math.pi
        while d < -math.pi:
            d += 2.0 * math.pi
        psi += d
        prev = cur
    frac = psi / (2.0 * math.pi * fref * ((b - a) / SR))
    return 1200.0 * math.log2(1.0 + frac)


def check_duplex_shimmer(binpath):
    """M9.2 (README §8.1): the duplex/aliquot shimmer. On a treble note (C6) it adds
    energy at the aliquot 4*f0 that SUSTAINS past the bridge-damped speaking partial,
    isolated by differencing a duplex-on and duplex-off render (§12.2's lesson)."""
    f0 = 1046.5  # C6
    on = render(binpath, "pianoduplex", 1)
    off = render(binpath, "pianoduplex", 0)
    diff = [a - b for a, b in zip(on, off)]

    note_peak = peak(off)
    shimmer_peak = peak(diff)
    if note_peak < 1e-3:
        raise Failure(f"C6 note is silent (peak {note_peak:.2e}) — cannot judge duplex")
    if shimmer_peak < note_peak * 1e-3:
        raise Failure(f"duplex contributes nothing (peak {shimmer_peak:.2e}) — stage lost")
    if shimmer_peak > note_peak * 0.2:
        raise Failure(f"duplex peak {shimmer_peak:.3f} is {shimmer_peak/note_peak:.2f}x the "
                      "note — that is a second voice, not a shimmer")

    # (a) energy sits at the aliquot 4*f0, not at an off-aliquot bin.
    early = diff[2400:2400 + 8192]
    at_aliquot = goertzel_mag(early, 4.0 * f0)
    off_aliquot = goertzel_mag(early, 3.3 * f0)
    if at_aliquot < off_aliquot * 3.0:
        raise Failure(f"duplex energy not at the aliquot: 4f0={at_aliquot:.2e} "
                      f"off={off_aliquot:.2e}")

    # (b) it sustains past the string's own partial: the aliquot bin decays more
    # slowly with the duplex than the bare string partial does.
    def late_over_early(sig):
        e = goertzel_mag(sig[2400:2400 + 8192], 4.0 * f0)
        l = goertzel_mag(sig[25000:25000 + 8192], 4.0 * f0)
        return l / max(1e-12, e)

    shimmer_sustain = late_over_early(diff)
    string_sustain = late_over_early(off)
    if shimmer_sustain < string_sustain * 2.0:
        raise Failure(f"duplex does not sustain past the string partial: shimmer "
                      f"{shimmer_sustain:.3f} vs string {string_sustain:.3f}")
    return (f"C6 shimmer {20*math.log10(shimmer_peak/note_peak):.0f} dB rel note, at 4*f0, "
            f"sustains {shimmer_sustain/max(1e-9,string_sustain):.0f}x longer than the partial")


def check_felt_hysteresis_rate_dependent(binpath):
    """M9.3 (README §6, REQ-piano-2 amended): the Stulov felt relaxation is a real,
    rate-dependent, dissipative stage in the rendered audio. Isolated by differencing a
    relaxation-on and relaxation-off render of a C3 (§12.2's lesson): the difference is
    the felt term's contribution, and because the term is rate-dependent its contribution
    RELATIVE to the note differs between a hard and a soft strike — which a fixed
    load/unload branch could not produce. (The exact restitution-vs-velocity law is pinned
    numerically by the unit test; here we confirm it survives into the WAV path.)"""
    def rel_contribution(vel):
        on = render(binpath, "pianofelt", round(vel * 100))
        off = render(binpath, "pianofelt", -round(vel * 100))
        diff = [a - b for a, b in zip(on, off)]
        note = rms(off)
        if note < 1e-3:
            raise Failure(f"C3 note silent at v={vel} (rms {note:.2e})")
        return rms(diff) / note

    # Wide velocity spread: the coupled (yielding-string) contact lengthens with the
    # strike, so the rate-dependence is clearest between a hard and a very soft blow.
    hard = rel_contribution(0.9)
    soft = rel_contribution(0.1)
    if hard < 1e-3:
        raise Failure(f"felt relaxation contributes nothing to the audio (rel {hard:.2e}) — "
                      "the Stulov stage is not reaching the output")
    spread = abs(hard - soft) / max(hard, soft)
    if spread < 0.15:
        raise Failure(f"felt contribution is ~velocity-independent (hard {hard:.4f}, "
                      f"soft {soft:.4f}, spread {spread*100:.0f}%) — that is the branch "
                      "model, not the rate-dependent Stulov relaxation")
    return (f"felt relaxation audible & rate-dependent: rel contribution "
            f"hard {hard:.3f} vs soft {soft:.3f} (spread {spread*100:.0f}%)")


def check_una_corda_softer(binpath):
    """M9.4 (README §9, REQ-piano-16 amended): the soft pedal strikes a subset of the
    unison strings (C4 trichord 3->2), so the rendered note is measurably softer than a
    normal strike — the S/U = 2/3 energy drop, produced by driving fewer strings rather
    than the old flat gain cut. REQ-piano-8's 'measurable change in the rendered signal'."""
    normal = render(binpath, "pianounacorda", 0)
    una = render(binpath, "pianounacorda", 1)
    n, u = rms(normal), rms(una)
    if n < 1e-3:
        raise Failure(f"normal C4 is silent (rms {n:.2e}) — cannot judge una corda")
    ratio = u / n
    if not (0.45 < ratio < 0.85):
        raise Failure(f"una corda RMS is {ratio:.2f}x normal (want ~2/3 for a 3->2 trichord) — "
                      "the subset-strike softening is off")
    return f"una corda softer: {ratio:.2f}x normal RMS (trichord 3->2 struck, ~S/U)"


def check_pitch_glide(binpath):
    """M8 acceptance (plan §M8): tension modulation / attack pitch glide. A hard bass
    blow starts sharp and glides down; a soft blow barely does. Measured through the
    rendered 16-bit audio by differencing a glide-on and glide-off render of the same
    C2 note (identical but for the partial tuning) — see _glide_cents.

    The plan's literal peak criterion (>= 2 cents in the first 50 ms, < 0.5 soft) is
    asserted exactly by the unit test via pitchModulation(): f0(t) = f0*(1+delta), so
    delta IS the f0 shift, and a 2-cent shift on a bass onset cannot be resolved to
    that precision by any single-window Goertzel/zero-crossing. This audio test proves
    the glide survives into the WAV and scales with velocity, measured over a settled
    [30, 130] ms window where the estimator matches ground truth."""
    f0 = 65.41  # C2
    hard_on = render(binpath, "pianoglide", 90)
    hard_off = render(binpath, "pianoglide", -90)
    soft_on = render(binpath, "pianoglide", 20)
    soft_off = render(binpath, "pianoglide", -20)

    hard4 = _glide_cents(hard_on, hard_off, f0, 4, 0.030, 0.130)
    hard2 = _glide_cents(hard_on, hard_off, f0, 2, 0.030, 0.130)
    soft4 = _glide_cents(soft_on, soft_off, f0, 4, 0.030, 0.130)

    if hard4 < 1.3:
        raise Failure(f"hard bass blow glides only {hard4:.3f} cents (need >= 1.3) — "
                      "the attack pitch glide is not reaching the audio")
    if soft4 >= 0.4:
        raise Failure(f"soft blow glides {soft4:.3f} cents (need < 0.4) — the glide is "
                      "not velocity-dependent as amplitude^2 requires")
    if hard4 < soft4 * 5.0:
        raise Failure(f"hard/soft glide ratio only {hard4 / max(1e-9, soft4):.1f}x "
                      "(need >= 5) — glide barely grows with velocity")
    # Uniform re-tune (## 12.5): every partial shifts by the SAME fraction, so the
    # glide measured at partial 2 and partial 4 must agree in cents.
    if abs(hard2 - hard4) > 0.4 * max(hard2, hard4):
        raise Failure(f"partial-2 glide {hard2:.3f}c and partial-4 glide {hard4:.3f}c "
                      "disagree — the shift is not a uniform re-tune of the series")
    return (f"C2 glide: hard {hard4:.2f}c vs soft {soft4:.2f}c "
            f"({hard4 / max(1e-9, soft4):.0f}x), uniform across partials (p2 {hard2:.2f}c)")


def check_parallel_render_is_identical(binpath):
    """REQ-compute-3: rendering through a worker pool must be BIT-IDENTICAL to
    rendering serially — not merely similar. Anything less would make the audio a
    function of thread scheduling, and would silently invalidate every numeric
    acceptance criterion the piano milestones rest on.

    This is what forces fixed shard-order summation in finishBlock(): float
    addition is not associative, so summing accumulators in completion order would
    fail this intermittently — the worst possible way to find out."""
    ref = render(binpath, "synthparallel", 0)   # serial executor
    if peak(ref) < 1e-3:
        raise Failure(f"serial reference is silent (peak {peak(ref):.2e})")
    for workers in (1, 3, 7):
        got = render(binpath, "synthparallel", workers)
        if len(got) != len(ref):
            raise Failure(f"{workers} workers: length {len(got)} != {len(ref)}")
        if got != ref:
            diffs = sum(1 for a, b in zip(ref, got) if a != b)
            worst = max(abs(a - b) for a, b in zip(ref, got))
            raise Failure(
                f"{workers} workers: {diffs}/{len(ref)} samples differ from serial "
                f"(worst {worst:.3e}) — parallel rendering changed the audio"
            )
    return f"serial == 1/3/7 workers, bit-identical over {len(ref)} samples"


# ───────────────────────── D1 primitives ─────────────────────────

def _rbj_mag_db(kind, f0, q, gain_db, f, fs=SR):
    """The RBJ cookbook response, computed here independently of the C++ (REQ-eq-1)."""
    w0 = 2 * math.pi * f0 / fs
    cw, sw = math.cos(w0), math.sin(w0)
    alpha = sw / (2 * q)
    A = 10 ** (gain_db / 40)
    if kind == "peak":
        b = [1 + alpha * A, -2 * cw, 1 - alpha * A]
        a = [1 + alpha / A, -2 * cw, 1 - alpha / A]
    elif kind == "lowpass":
        b = [(1 - cw) / 2, 1 - cw, (1 - cw) / 2]
        a = [1 + alpha, -2 * cw, 1 - alpha]
    w = 2 * math.pi * f / fs
    z1, z2 = complex(math.cos(-w), math.sin(-w)), complex(math.cos(-2 * w), math.sin(-2 * w))
    h = (b[0] + b[1] * z1 + b[2] * z2) / (a[0] + a[1] * z1 + a[2] * z2)
    return 20 * math.log10(abs(h))


def check_parametric_eq_matches_rbj(binpath):
    """ParametricEQ's measured gain at five frequencies = the RBJ formulas, to 0.1 dB."""
    worst = 0.0
    for f in (125.0, 700.0, 1000.0, 2500.0, 15000.0):
        y = render(binpath, "peq", f)[48000:]
        measured = 20 * math.log10(rms(y) / (0.5 / math.sqrt(2)))
        expected = _rbj_mag_db("peak", 1000.0, 1.0, 6.0, f) + _rbj_mag_db("lowpass", 12000.0, 0.7071, 0.0, f)
        worst = max(worst, abs(measured - expected))
        if abs(measured - expected) > 0.1:
            raise Failure(f"peq @{f} Hz: measured {measured:.3f} dB, RBJ says {expected:.3f} dB")
    return f"worst deviation {worst:.3f} dB over 5 frequencies"


def check_svf_matches_bilinear_prototype(binpath):
    """The TPT SVF low-pass = the bilinear transform of 1/(s^2 + k s + 1), prewarped at fc (REQ-svf-1)."""
    fc, fs = 1000.0, SR
    q = 0.70710678 * 2 ** (5.5 * 0.5)
    k = 1.0 / q
    worst = 0.0
    for f in (200.0, 1000.0, 3000.0, 9000.0):
        y = render(binpath, "svf", f)[48000:]
        measured = 20 * math.log10(rms(y) / (0.1 / math.sqrt(2)))
        wa = math.tan(math.pi * f / fs) / math.tan(math.pi * fc / fs)
        expected = -10 * math.log10((1 - wa * wa) ** 2 + (k * wa) ** 2)
        worst = max(worst, abs(measured - expected))
        if abs(measured - expected) > 0.15:
            raise Failure(f"svf @{f} Hz: measured {measured:.3f} dB, prototype says {expected:.3f} dB")
    return f"worst deviation {worst:.3f} dB over 4 frequencies (resonant peak {20*math.log10(q):.1f} dB)"


def check_decay_envelope_slope(binpath):
    """Noise x DecayEnvelope(200 ms): the windowed RMS falls 60 dB per 200 ms (REQ-decay-1)."""
    y = render(binpath, "noisedecay")
    win = 480  # 10 ms
    def level(i):
        return 20 * math.log10(rms(y[i * win:(i + 1) * win]))
    slope = (level(16) - level(2)) / (14 * 0.010)   # dB per second between 25 ms and 165 ms
    if abs(slope - (-300.0)) > 15.0:
        raise Failure(f"decay slope {slope:.1f} dB/s, expected -300 dB/s (60 dB per 200 ms)")
    return f"slope {slope:.1f} dB/s"


# ───────────────────────── D2 instruments ─────────────────────────

def _pitch(xs):
    """Frequency from the first to the last rising zero crossing."""
    ups = [i for i in range(1, len(xs)) if xs[i - 1] < 0.0 <= xs[i]]
    return (len(ups) - 1) * SR / (ups[-1] - ups[0]) if len(ups) > 1 else 0.0


def check_synth2_equal_temperament(binpath):
    """BasicSynth plays 440·2^((n−69)/12), computed here (REQ-synth2-2)."""
    worst = 0.0
    for note in (45, 69, 81):
        want = 440.0 * 2 ** ((note - 69) / 12)
        got = _pitch(render(binpath, "synth2", note)[4800:])
        cents = 1200 * math.log2(got / want)
        worst = max(worst, abs(cents))
        if abs(cents) > 1.0:
            raise Failure(f"note {note}: {got:.2f} Hz, expected {want:.2f} Hz ({cents:+.2f} cents)")
    return f"worst {worst:.3f} cents over 3 notes"


def check_kick_settles_on_its_tuned_fundamental(binpath):
    """The kick's pitch falls to 48·2^(tune/12) Hz and starts well over an octave above it (REQ-drum-2)."""
    for tune in (0.0, 7.0):
        y = render(binpath, "kick", tune)
        want = 48.0 * 2 ** (tune / 12)
        late = _pitch(y[9600:19200])
        early = _pitch(y[0:1440])
        if abs(1200 * math.log2(late / want)) > 50:
            raise Failure(f"kick tune {tune}: settles at {late:.1f} Hz, expected {want:.1f} Hz")
        if early < 2 * late:
            raise Failure(f"kick tune {tune}: no sweep — {early:.1f} Hz early vs {late:.1f} Hz late")
    return f"tune 0 → {_pitch(render(binpath, 'kick', 0.0)[9600:19200]):.1f} Hz, tune +7 → {late:.1f} Hz"


# ───────────────────────── D3 the registry ─────────────────────────

def check_registry_eq_by_name(binpath):
    """A parameter written by NAME through the registry does the module's math (REQ-device-2)."""
    worst = 0.0
    for f in (300.0, 1000.0, 3000.0):
        y = render(binpath, "deviceeq", f)[48000:]
        measured = 20 * math.log10(rms(y) / (0.5 / math.sqrt(2)))
        expected = _rbj_mag_db("peak", 1000.0, 1.0, 6.0, f)
        worst = max(worst, abs(measured - expected))
        if abs(measured - expected) > 0.1:
            raise Failure(f"registry eq @{f} Hz: {measured:.3f} dB, RBJ says {expected:.3f} dB")
    return f"worst deviation {worst:.3f} dB"


# ───────────────────────── D4 dynamics for EDM ─────────────────────────

def check_limiter_ceiling(binpath):
    """(L1)–(L5): driven 18 dB into a −1 dBFS ceiling, no sample is above it, and it got louder."""
    ceiling = 10 ** (-1 / 20)
    lsb = 1 / 32767
    loud = render(binpath, "limiter", 18.0)
    plain = render(binpath, "limiter", 0.0)
    peak = max(abs(x) for x in loud)
    if peak > ceiling + lsb:
        raise Failure(f"limiter peak {peak:.5f} above the ceiling {ceiling:.5f}")
    # the ceiling caps how much louder a mix peaking at 0.7 can get; driven, it must use that room:
    # louder, and its RMS at least half the ceiling (limiting, not muting)
    gain_db = 20 * math.log10(rms(loud) / rms(plain))
    if gain_db < 3.0 or rms(loud) < 0.5 * ceiling:
        raise Failure(f"limiter: {gain_db:.2f} dB louder, RMS {rms(loud):.3f} for 18 dB of drive")
    return f"peak {20 * math.log10(peak):.3f} dBFS (ceiling −1.000), {gain_db:.1f} dB louder, RMS {rms(loud) / ceiling:.2f} of the ceiling"


def true_peak(y, factor=8, half=32):
    """The peak of y's band-limited reconstruction, `factor` points a sample: a Blackman-windowed sinc of 2·half
    taps a phase — an interpolator of its own, not the library's (README (T1)'s Kaiser design)."""
    phases = []
    for p in range(1, factor):
        frac = p / factor
        taps = []
        for k in range(-half + 1, half + 1):
            x = k - frac                      # the tap at y[n + k] for the point n + frac
            w = 0.42 + 0.5 * math.cos(math.pi * x / half) + 0.08 * math.cos(2 * math.pi * x / half)
            taps.append((k, w * (math.sin(math.pi * x) / (math.pi * x))))
        phases.append(taps)
    most = max(abs(v) for v in y)
    for n in range(half, len(y) - half):
        for taps in phases:
            v = 0.0
            for k, h in taps:
                v += h * y[n + k]
            if abs(v) > most:
                most = abs(v)
    return most


def check_limiter_true_peak(binpath):
    """REQ-fx-limiter-2 (L6): with True Peak on, the output's peak BETWEEN samples as BS.1770-4 defines dBTP — at 4×
    — and at 8×, every point either 4× grid has — measured here by an interpolator of this file's own (Blackman, 64
    taps a phase), stays at the −1 dB ceiling; off, the same signal goes ≈ 3 dB over it."""
    ceiling = -1.0
    on = render(binpath, "limiter_tp", 1)
    off = render(binpath, "limiter_tp", 0)
    tp_on = 20 * math.log10(true_peak(on, factor=4))
    tp_off = 20 * math.log10(true_peak(off, factor=4))
    tp_on8 = 20 * math.log10(true_peak(on, factor=8))
    if max(tp_on, tp_on8) > ceiling + 0.005: # the two kernels agree to ±0.003 dB below 16 kHz; 16-bit PCM adds 0.0002
        raise Failure(f"true-peak mode: {tp_on:.4f} dBTP (8×: {tp_on8:.4f}), over the {ceiling} ceiling")
    if tp_on < ceiling - 1.0:
        raise Failure(f"true-peak mode: {tp_on:.3f} dBTP — muting, not limiting")
    if tp_off < ceiling + 2.0:
        raise Failure(f"sample-peak mode: {tp_off:.3f} dBTP — the test signal does not peak between samples")
    return f"on {tp_on:.3f} dBTP (8×: {tp_on8:.3f}), off {tp_off:.3f} dBTP (ceiling −1.000)"


def check_dither_is_triangular(binpath):
    """REQ-out-dither-1 (D1)–(D3): on a step, TPDF of ±1 LSB writes the step below, the step and the step above
    1/8, 3/4, 1/8 of the time (the triangle's tails past ±½); half way, the two neighbours ½ each — counted here
    from the integers in the file, nothing of the library's."""
    def counts(frac):
        y = render(binpath, "dither", frac)
        ks = [round(v * 32767) for v in y]
        n = len(ks)
        c = {}
        for k in ks:
            c[k] = c.get(k, 0) + 1
        return {k: v / n for k, v in c.items()}
    on = counts(0.0)
    want = {999: 0.125, 1000: 0.75, 1001: 0.125}
    if set(on) != set(want) or any(abs(on[k] - want[k]) > 0.01 for k in want):
        raise Failure(f"dither on a step: {sorted(on.items())}, want 1/8 · 3/4 · 1/8")
    half = counts(0.5)
    if set(half) != {1000, 1001} or abs(half[1000] - 0.5) > 0.01:
        raise Failure(f"dither half way: {sorted(half.items())}, want ½ · ½")
    return f"on a step {on[999]:.3f} / {on[1000]:.3f} / {on[1001]:.3f}; half way {half[1000]:.3f} / {half[1001]:.3f}"


def check_glide_and_bend(binpath):
    """REQ-synth2-8 (Y8): a legato glide is linear in semitones — 100 ms into a 200 ms slide from A3 to A4 the pitch is
    their midpoint, Eb4 (311.1 Hz), measured here from zero crossings; before, A3; after, A4. REQ-synth2-7 (Y9): the
    wheel fully up is two semitones: B4 (493.9 Hz)."""
    y = render(binpath, "glide")
    fs = 48000.0

    def hz(a, b):
        a, b = int(a * fs), int(b * fs)
        first = last = None
        n = 0
        for i in range(a + 1, b):
            if y[i - 1] < 0.0 <= y[i]:
                t = (i - 1) + y[i - 1] / (y[i - 1] - y[i])
                if first is None:
                    first = t
                else:
                    n += 1
                last = t
        return n * fs / (last - first)

    checks = [("A3 before", hz(0.30, 0.48), 220.0, 0.005), ("the midpoint", hz(0.595, 0.605), 440.0 * 2 ** (-6 / 12), 0.015),
              ("A4 after", hz(0.75, 0.88), 440.0, 0.005), ("bent up", hz(0.95, 1.15), 440.0 * 2 ** (2 / 12), 0.005)]
    for name, got, want, tol in checks:
        if abs(got / want - 1.0) > tol:
            raise Failure(f"glide: {name} {got:.2f} Hz, want {want:.2f}")
    return ", ".join(f"{name} {got:.1f} Hz" for name, got, _, _ in checks)


def check_sidechain_pump(binpath):
    """(C1)–(C3) keyed: the bass dips after every kick, by at most the key's full reduction; not without a key."""
    def dips(y):
        out = []
        for k in range(1, 4):                         # kicks at 0.5, 1.0, 1.5 s (the first settles in)
            t0 = int(k * 0.5 * 48000)
            during = rms(y[t0 + 960:t0 + 1920])      # 20–40 ms after the kick
            before = rms(y[t0 - 2400:t0 - 960])      # 30–50 ms before it
            out.append(20 * math.log10(before / during))
        return out
    keyed = dips(render(binpath, "sidechain", 1))
    free = dips(render(binpath, "sidechain", 0))
    # a 0 dBFS key through −30 dB at 4:1 can take at most 22.5 dB
    if min(keyed) < 6.0 or max(keyed) > 22.5:
        raise Failure(f"sidechain dips {keyed} dB: want 6 … 22.5")
    if max(abs(d) for d in free) > 0.5:
        raise Failure(f"no key, yet the bass moved {free} dB")
    return f"keyed dips {min(keyed):.1f}–{max(keyed):.1f} dB; unkeyed {max(abs(d) for d in free):.2f} dB"


# ───────────────────────── D5 the sampler ─────────────────────────

def check_sampler_pitch(binpath):
    """(S1): a 220 Hz recording at 44.1 kHz plays 220·2^(n/12) Hz at 48 kHz, n semitones from its root."""
    out = []
    for n in (0, 7, 12, -12):
        # the note lasts 22050 recorded frames at 2^(n/12)·44100/48000 a sample: measure inside 90 % of it
        lasts = 22050 * 48000 / 44100 / 2 ** (n / 12)
        y = render(binpath, "sampler", n)[:int(0.9 * min(24000, lasts))]
        want = 220.0 * 2 ** (n / 12)
        got = rising_zero_crossings(y) / (len(y) / SR)
        if abs(got - want) / want > 0.02:
            raise Failure(f"sampler {n:+d} st: {got:.1f} Hz, want {want:.1f}")
        if goertzel_mag(y, want) < 10 * goertzel_mag(y, 220.0 if n else 330.0):
            raise Failure(f"sampler {n:+d} st: not a clean {want:.1f} Hz tone")
        out.append(f"{n:+d}→{got:.0f}")
    return "Hz " + " ".join(out)


def check_sampler_slices(binpath):
    """(S7): key root + k plays slice k of eight — tone 200 + 100·k Hz, as recorded — and is over at its 6000th frame."""
    out = []
    for k in (0, 3, 7):
        y = render(binpath, "sampler_slices", k)
        want = 200.0 + 100.0 * k
        up = [i for i in range(1, 5900) if y[i - 1] < 0.0 <= y[i]]          # whole cycles, first to last rising crossing
        got = (len(up) - 1) / ((up[-1] - up[0]) / SR)
        if abs(got - want) / want > 0.02:
            raise Failure(f"slice {k}: {got:.1f} Hz, want {want:.1f}")
        if max(abs(v) for v in y[6010:]) > 1e-4:
            raise Failure(f"slice {k}: sounds past its end")
        out.append(f"{k}→{got:.0f}")
    return "Hz " + " ".join(out)


def check_onsets_find_the_drums(binpath):
    """(O1)–(O5): a Drum Machine's four hits through the registry, found within 5 ms each, nothing else."""
    y = render(binpath, "onsets")
    found = [i for i, v in enumerate(y) if abs(v) > 0.25]
    want = [12000, 36000, 60000, 84000]
    if len(found) != len(want) or any(abs(f - w) > 0.005 * SR for f, w in zip(found, want)):
        raise Failure(f"onsets at {found}, want {want} (±{int(0.005 * SR)})")
    return "found " + " ".join(f"{f - w:+d}" for f, w in zip(found, want))


def check_stretch_keeps_the_pitch(binpath):
    """(P1)-(P5): 2 s of 440 Hz made 1.6 times as long — 3.2 s, still 440 Hz (0.2 %)."""
    y = render(binpath, "stretch", 1.6)
    if abs(len(y) - round(1.6 * 2 * SR)) > 0:
        raise Failure(f"{len(y)} frames, want {round(1.6 * 2 * SR)}")
    mid = y[len(y) // 5: 4 * len(y) // 5]
    freq = rising_zero_crossings(mid) / (len(mid) / SR)
    if abs(freq / 440.0 - 1.0) > 0.002:
        raise Failure(f"stretched 440 Hz reads {freq:.2f} Hz")
    return f"{len(y)} frames, {freq:.2f} Hz"


def check_pitch_moves_the_length_stays(binpath):
    """(P8), (R1)-(R3): 2 s of 440 Hz five semitones up — 587.33 Hz (0.2 %), 2 s long."""
    y = render(binpath, "pitch", 5.0)
    want = 440.0 * 2 ** (5 / 12)
    if len(y) != 2 * SR:
        raise Failure(f"{len(y)} frames, want {2 * SR}")
    mid = y[len(y) // 5: 4 * len(y) // 5]
    freq = rising_zero_crossings(mid) / (len(mid) / SR)
    if abs(freq / want - 1.0) > 0.002:
        raise Failure(f"shifted reads {freq:.2f} Hz, want {want:.2f}")
    return f"{len(y)} frames, {freq:.2f} Hz"


def check_tempo_of_a_drum_groove(binpath):
    """(B1)-(B5): the Drum Machine playing a backbeat at 124 and at 87 bpm, 6.1 s (no whole beat) - each within 0.5 bpm."""
    said = []
    for bpm in (124.0, 87.0):
        out = os.path.join(tempfile.gettempdir(), f"arstro_tempo_{bpm}.wav")
        r = subprocess.run([binpath, "tempo", out, str(bpm)], capture_output=True, text=True)
        if r.returncode != 0:
            raise Failure("render 'tempo' failed: " + r.stderr)
        got = float(r.stdout.split("bpm=")[1].split()[0])
        if abs(got - bpm) > 0.5:
            raise Failure(f"a {bpm} bpm groove read {got:.3f}")
        said.append(f"{bpm:g}->{got:.2f}")
    return " ".join(said)


def check_separation_hears_tone_and_clicks(binpath):
    """REQ-analysis-2, (H1)-(H4): a 440 Hz tone with a click every quarter second, split - the harmonic half reads
    440 Hz between the clicks and keeps their peaks under the tone's (+15 %); the percussive half has 90 % of its energy
    within 4 ms of a click."""
    h = render(binpath, "separate", 0)
    p = render(binpath, "separate", 1)
    clicks = list(range(6000, 2 * SR, 12000))
    mid = h[6000 + 3000: 6000 + 9000]
    freq = rising_zero_crossings(mid) / (len(mid) / SR)
    if abs(freq / 440.0 - 1.0) > 0.002:
        raise Failure(f"the harmonic half reads {freq:.2f} Hz")
    peak = max(max(abs(v) for v in h[c - 96: c + 192]) for c in clicks)
    if peak > 0.3 * 1.15:
        raise Failure(f"the harmonic half keeps a click: peak {peak:.3f}")
    near = set()
    for c in clicks:
        near.update(range(c - int(0.004 * SR), c + int(0.004 * SR)))
    total = sum(v * v for v in p) or 1e-30
    inside = sum(p[i] * p[i] for i in near if i < len(p))
    if inside / total < 0.9:
        raise Failure(f"the percussive half: {100 * inside / total:.1f} % of its energy at the clicks")
    return f"{freq:.2f} Hz, click peak {peak:.3f}, percussive {100 * inside / total:.1f} % at the clicks"


def check_transcription_of_a_synth_melody(binpath):
    """REQ-analysis-3, (T1)-(T6): the Basic Synth (one saw, a short release) playing A4, C5, C5, E5 50 ms apart - four
    notes, their pitches, each start within 10 ms."""
    out = os.path.join(tempfile.gettempdir(), "arstro_transcribe.wav")
    r = subprocess.run([binpath, "transcribe", out], capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure("render 'transcribe' failed: " + r.stderr)
    found = [(int(a), float(b)) for a, b in (n.split("@") for n in r.stdout.split("notes=")[1].split()[0].split(",") if n)]
    want = [(69, 0.10), (72, 0.60), (72, 1.10), (76, 1.60)]
    if len(found) != len(want) or any(fp != wp or abs(fs - ws) > 0.010 for (fp, fs), (wp, ws) in zip(found, want)):
        raise Failure(f"found {found}, want {want}")
    return " ".join(f"{p}@{s:.3f}" for p, s in found)


def check_chords_of_a_synth_progression(binpath):
    """REQ-analysis-4, (C1)-(C6): the Basic Synth (one saw) playing C, Am, F, G a second each - those four, at their seconds."""
    out = os.path.join(tempfile.gettempdir(), "arstro_chords.wav")
    r = subprocess.run([binpath, "chords", out], capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure("render 'chords' failed: " + r.stderr)
    found = [(a, float(b)) for a, b in (c.split("@") for c in r.stdout.split("chords=")[1].split()[0].split(",") if c)]
    want = [("C", 0.0), ("Am", 1.0), ("F", 2.0), ("G", 3.0)]
    if found != want:
        raise Failure(f"found {found}, want {want}")
    return " ".join(f"{n}@{s:g}" for n, s in found)


CHECKS = [
    ("gain_doubles_amplitude", check_gain),
    ("oscillator_frequency", check_oscillator_frequency),
    ("waveform_selection", check_waveform_selection),
    ("lowpass_attenuation", check_lowpass_attenuation),
    ("adsr_envelope_shape", check_adsr_shape),
    ("reverb_stereo_decorrelation", check_reverb_stereo_decorrelation),
    ("synth_deterministic_nonsilent", check_synth_deterministic_nonsilent),
    ("piano_inharmonicity", check_piano_inharmonicity),
    ("piano_damper_decay", check_piano_damper),
    ("piano_top_octave_no_damper", check_piano_top_octave_no_damper),
    ("piano_duplex_shimmer", check_duplex_shimmer),
    ("piano_una_corda_softer", check_una_corda_softer),
    ("piano_felt_hysteresis_rate_dependent", check_felt_hysteresis_rate_dependent),
    ("piano_voice_reuse_bounded", check_piano_voice_reuse_bounded),
    ("piano_bandwidth", check_piano_bandwidth),
    ("piano_spectral_evolution", check_piano_spectral_evolution),
    ("piano_double_decay", check_piano_double_decay),
    ("soundboard_colours_treble", check_soundboard_colours_treble),
    ("piano_sympathetic_resonance", check_piano_sympathetic_resonance),
    ("piano_register_voicing", check_piano_register_voicing),
    ("piano_phantom_partials", check_piano_phantom_partials),
    ("piano_pitch_glide", check_pitch_glide),
    ("parallel_render_is_identical", check_parallel_render_is_identical),
    ("parametric_eq_matches_rbj", check_parametric_eq_matches_rbj),
    ("svf_matches_bilinear_prototype", check_svf_matches_bilinear_prototype),
    ("decay_envelope_slope", check_decay_envelope_slope),
    ("synth2_equal_temperament", check_synth2_equal_temperament),
    ("kick_settles_on_its_tuned_fundamental", check_kick_settles_on_its_tuned_fundamental),
    ("registry_eq_by_name", check_registry_eq_by_name),
    ("limiter_ceiling", check_limiter_ceiling),
    ("limiter_true_peak", check_limiter_true_peak),
    ("dither_triangular", check_dither_is_triangular),
    ("glide_and_bend", check_glide_and_bend),
    ("sidechain_pump", check_sidechain_pump),
    ("sampler_pitch", check_sampler_pitch),
    ("sampler_slices", check_sampler_slices),
    ("onsets_find_the_drums", check_onsets_find_the_drums),
    ("stretch_keeps_the_pitch", check_stretch_keeps_the_pitch),
    ("pitch_moves_the_length_stays", check_pitch_moves_the_length_stays),
    ("tempo_of_a_drum_groove", check_tempo_of_a_drum_groove),
    ("separation_hears_tone_and_clicks", check_separation_hears_tone_and_clicks),
    ("transcription_of_a_synth_melody", check_transcription_of_a_synth_melody),
    ("chords_of_a_synth_progression", check_chords_of_a_synth_progression),
]


def check_meters_match_bs1770(binpath):
    """REQ-meter-1/2: the LoudnessMeter's integrated loudness against BS.1770-4 computed here from the standard's
    own 48 kHz coefficient table and its gating (every block kept — no histogram); the TruePeakMeter against the
    signal's continuous peak, evaluated 32 times a sample from its formula."""
    out = os.path.join(tempfile.gettempdir(), "arstro_meters.wav")
    r = subprocess.run([binpath, "meters", out], capture_output=True, text=True)
    if r.returncode != 0:
        raise Failure("render 'meters' failed: " + r.stderr)
    said = dict(kv.split("=") for kv in r.stdout.split())
    pi2 = 2.0 * math.pi

    def sig(ch, t):
        x = (0.3 * math.sin(pi2 * 1000 * t) + 0.2 * math.sin(pi2 * 5000 * t + 0.3)) if ch == 0 else \
            (0.3 * math.sin(pi2 * 1000 * t) + 0.25 * math.sin(pi2 * 100 * t + 1.1))
        if 2.0 <= t < 2.1:
            x += 0.4 * math.sin(pi2 * 12000 * t + math.pi / 4)
        return x if t < 4.0 else 0.05 * x
    n = 8 * SR
    # BS.1770-4 Table 1 / Table 2 (48 kHz)
    s1 = ([1.53512485958697, -2.69169618940638, 1.19839281085285], [1.0, -1.69065929318241, 0.73248077421585])
    s2 = ([1.0, -2.0, 1.0], [1.0, -1.99004745483398, 0.99007225036621])
    sq = []
    for ch in (0, 1):
        z1 = z2 = w1 = w2 = 0.0
        out_sq = []
        for i in range(n):
            x = sig(ch, i / SR)
            (b0, b1, b2), (_, a1, a2) = s1
            y = b0 * x + z1
            z1 = b1 * x - a1 * y + z2
            z2 = b2 * x - a2 * y
            (c0, c1, c2), (_, d1, d2) = s2
            v = c0 * y + w1
            w1 = c1 * y - d1 * v + w2
            w2 = c2 * y - d2 * v
            out_sq.append(v * v)
        sq.append(out_sq)
    blk, hop = int(0.4 * SR), int(0.1 * SR)
    zs = []
    for start in range(0, n - blk + 1, hop):
        zs.append(sum(sq[0][start:start + blk]) / blk + sum(sq[1][start:start + blk]) / blk)
    lk = lambda z: -0.691 + 10 * math.log10(z) if z > 0 else -1e9
    above = [z for z in zs if lk(z) > -70]
    gate = lk(sum(above) / len(above)) - 10
    gated = [z for z in above if lk(z) > gate]
    want = lk(sum(gated) / len(gated))
    got = float(said["integrated"])
    if abs(got - want) > 0.05:
        raise Failure(f"integrated {got:.3f} LUFS, BS.1770-4 says {want:.3f}")
    # the true peak: the formula's continuous maximum
    peak = 0.0
    for ch in (0, 1):
        for i in range(int(1.95 * SR), int(2.15 * SR)):
            for k in range(32):
                peak = max(peak, abs(sig(ch, (i + k / 32.0) / SR)))
    tp_want = 20 * math.log10(peak)
    tp_got = float(said["truepeak"])
    sample_peak = max(abs(sig(ch, i / SR)) for ch in (0, 1) for i in range(int(1.95 * SR), int(2.15 * SR)))
    if abs(tp_got - tp_want) > 0.3 or tp_got < 20 * math.log10(sample_peak) - 1e-6:
        raise Failure(f"true peak {tp_got:.3f} dBTP, the signal's is {tp_want:.3f} (its sample peak {20 * math.log10(sample_peak):.3f})")
    return f"integrated {got:.3f} vs {want:.3f} LUFS; true peak {tp_got:.2f} vs {tp_want:.2f} dBTP over a {20 * math.log10(sample_peak):.2f} dB sample peak"


CHECKS.append(("meters_match_bs1770", check_meters_match_bs1770))


def sine_fit(y, f):
    """Least squares: a·sin + b·cos at `f` Hz (48 kHz frames) — the amplitude, and what is left over."""
    w = 2 * math.pi * f / SR
    ss = sc = cc = ys = yc = 0.0
    for k, v in enumerate(y):
        sn, cs = math.sin(w * k), math.cos(w * k)
        ss += sn * sn; sc += sn * cs; cc += cs * cs; ys += v * sn; yc += v * cs
    det = ss * cc - sc * sc
    a, b = (ys * cc - yc * sc) / det, (yc * ss - ys * sc) / det
    e = sum((v - a * math.sin(w * k) - b * math.cos(w * k)) ** 2 for k, v in enumerate(y))
    p = sum((a * math.sin(w * k) + b * math.cos(w * k)) ** 2 for k in range(len(y)))
    return math.hypot(a, b), 10 * math.log10(p / max(e, 1e-30))


def phase_at(y, f):
    w = 2 * math.pi * f / SR
    re = sum(v * math.cos(w * k) for k, v in enumerate(y))
    im = sum(v * math.sin(w * k) for k, v in enumerate(y))
    return math.atan2(im, re)


def check_follower_holds_the_clock(binpath):
    """REQ-resample-2/3: a consumer 1000 ppm fast, two simulated minutes on — its last 2 s carry 1 kHz at
    48000/48048 of it (the producer's second, played on the consumer's crystal: 1e-6), at its level (0.05 dB),
    clean to 16 bits (SINAD > 85 dB)."""
    y = render(binpath, "follower", 1000)
    want = 1000.0 * 48000.0 / (48000.0 * 1.001)
    h = len(y) // 2
    # the frequency from how far the phase got ahead of `want`'s between the halves (the DFT's angle is −θ)
    d = (phase_at(y[:h], want) - phase_at(y[h:], want)) - 2 * math.pi * want * h / SR
    d = (d + math.pi) % (2 * math.pi) - math.pi
    f = want + d / (2 * math.pi * h / SR)
    amp, sinad = sine_fit(y, f)
    if abs(f / want - 1.0) > 1e-6:
        raise Failure(f"{f:.6f} Hz, want {want:.6f}")
    if abs(20 * math.log10(amp / 0.5)) > 0.05:
        raise Failure(f"amplitude {amp:.5f}, want 0.5")
    if sinad < 85.0:
        raise Failure(f"SINAD {sinad:.1f} dB")
    return f"{f:.6f} Hz (want {want:.6f}), SINAD {sinad:.1f} dB"


CHECKS.append(("follower_holds_the_clock", check_follower_holds_the_clock))


def goertzel(y, f):
    w = 2 * math.pi * f / SR
    re = sum(v * math.cos(w * k) for k, v in enumerate(y))
    im = sum(v * math.sin(w * k) for k, v in enumerate(y))
    return 2 * math.hypot(re, im) / len(y)


def check_wavetable_plays_its_note(binpath):
    """REQ-wavetable-3: the registry's wavetable plays A4 at 440 Hz (0.2 %), its defaults rich (the 3rd harmonic over
    −20 dB); set to one voice at position 0, a sine (the 2nd and 3rd under −40 dB)."""
    rich = render(binpath, "wavetable", 0)[SR // 4: SR // 4 + 24000]  # 0.5 s: 220 whole cycles
    pure = render(binpath, "wavetable", 1)[SR // 4: SR // 4 + 24000]
    freq = rising_zero_crossings(pure) / (len(pure) / SR)
    if abs(freq / 440.0 - 1.0) > 0.002:
        raise Failure(f"A4 reads {freq:.2f} Hz")
    f1r, f3r = goertzel(rich, 440.0), goertzel(rich, 1320.0)
    f1, f2, f3 = goertzel(pure, 440.0), goertzel(pure, 880.0), goertzel(pure, 1320.0)
    r3 = 20 * math.log10(f3r / f1r)
    p2, p3 = 20 * math.log10(max(f2, 1e-12) / f1), 20 * math.log10(max(f3, 1e-12) / f1)
    if r3 < -20.0:
        raise Failure(f"its defaults are thin: the 3rd harmonic at {r3:.1f} dB")
    if p2 > -40.0 or p3 > -40.0:
        raise Failure(f"position 0 is no sine: {p2:.1f} / {p3:.1f} dB")
    return f"{freq:.2f} Hz; defaults' 3rd {r3:.1f} dB; the sine's 2nd {p2:.1f}, 3rd {p3:.1f} dB"


CHECKS.append(("wavetable_plays_its_note", check_wavetable_plays_its_note))


def bessel_j(n, x):
    if n < 0:
        return (-1) ** n * bessel_j(-n, x)  # J_{−n} = (−1)^n J_n
    total, term = 0.0, (x / 2) ** n / math.factorial(n)
    for k in range(40):
        total += term
        term *= -(x * x / 4) / ((k + 1) * (k + 1 + n))
    return total


def check_fm_plays_bessel_sidebands(binpath):
    """REQ-fm-3: the registry's FM synth on A4 — a carrier and a modulator both at 440 Hz, index 1 rad: its harmonics are
    the Bessel sums J_{h−1}(1) − J_{−h−1}(1) of the carrier (1 %), at 440 Hz; its defaults sound there too."""
    y = render(binpath, "fm", 1)[SR // 10: SR // 10 + 24000]  # 0.5 s: 220 whole cycles
    a = [goertzel(y, 440.0 * h) for h in (1, 2, 3)]
    # 1:1 — sideband n lands on harmonic 1 + n; the negative ones fold (sin(−x) = −sin x)
    want = [abs(bessel_j(h - 1, 1.0) - bessel_j(-h - 1, 1.0)) for h in (1, 2, 3)]
    r2, r3 = a[1] / a[0], a[2] / a[0]
    w2, w3 = want[1] / want[0], want[2] / want[0]
    if abs(r2 / w2 - 1.0) > 0.01 or abs(r3 / w3 - 1.0) > 0.02:
        raise Failure(f"harmonics {r2:.4f}, {r3:.4f} of the 1st; Bessel {w2:.4f}, {w3:.4f}")
    rich = render(binpath, "fm", 0)[SR // 10: SR // 10 + 24000]
    # at its pitch: over whole cycles of 440 Hz, a tone 4 Hz off would read near nothing at 440 (two bins away)
    on, off = goertzel(y, 440.0), goertzel(y, 444.0)
    if on < 50 * off:
        raise Failure(f"A4 is not at 440 Hz: {on:.4f} at 440, {off:.4f} at 444")
    if goertzel(rich, 440.0) < 1e-4:
        raise Failure("its defaults are silent at 440 Hz")
    return f"at 440 Hz ({20 * math.log10(on / off):.0f} dB over 444); the 2nd {r2:.4f} (Bessel {w2:.4f}), the 3rd {r3:.4f} (Bessel {w3:.4f})"


CHECKS.append(("fm_plays_bessel_sidebands", check_fm_plays_bessel_sidebands))


def check_multisample_chooses_by_velocity(binpath):
    """REQ-multisample-3: an SFZ of two velocity layers — the soft note is the soft sound (220 Hz), the loud the loud
    (330 Hz), each without the other (−60 dB)."""
    y = render(binpath, "multisample", 0)
    h = len(y) // 2
    soft, loud = y[2400:2400 + 19200], y[h + 2400:h + 2400 + 19200]
    s220, s330, l220, l330 = goertzel(soft, 220.0), goertzel(soft, 330.0), goertzel(loud, 220.0), goertzel(loud, 330.0)
    if s220 < 0.01 or l330 < 0.01:
        raise Failure(f"a layer is silent: soft {s220:.4f}, loud {l330:.4f}")
    if s330 > s220 * 1e-3 or l220 > l330 * 1e-3:
        raise Failure(f"the layers mix: soft holds {s330:.5f} of 330 Hz, loud {l220:.5f} of 220 Hz")
    return f"soft 220 Hz {s220:.3f}, loud 330 Hz {l330:.3f}"


CHECKS.append(("multisample_chooses_by_velocity", check_multisample_chooses_by_velocity))


def check_granular_plays_its_pitch(binpath):
    """REQ-granular-2: a cloud of a 440 Hz sound rooted at A4 — A4 is 440 Hz, E5 its fifth (659.26 Hz), each with the
    other's pitch far under it."""
    y = render(binpath, "granular", 0)
    a4, e5 = y[4800:4800 + 38400], y[SR + 4800:SR + 4800 + 38400]
    fifth = 440.0 * 2 ** (7 / 12)
    on1, off1, on2, off2 = goertzel(a4, 440.0), goertzel(a4, fifth), goertzel(e5, fifth), goertzel(e5, 440.0)
    if on1 < 0.1 or on2 < 0.1:
        raise Failure(f"silent: A4 {on1:.3f}, E5 {on2:.3f}")
    if off1 > on1 * 0.02 or off2 > on2 * 0.02:
        raise Failure(f"pitches mixed: {off1:.4f} / {off2:.4f}")
    return f"A4 at 440 Hz {on1:.3f}, E5 at {fifth:.2f} Hz {on2:.3f}"


CHECKS.append(("granular_plays_its_pitch", check_granular_plays_its_pitch))


def check_808_is_tuned(binpath):
    """REQ-808-2: the registry's 808 on A1 — after its punch it sounds at 55 Hz (50 and 60 Hz far under), louder at its
    start than near its end (its 8 s decay: some 5.6 dB over 0.75 s)."""
    y = render(binpath, "808", 0)
    w = y[9600:9600 + 19200]  # 0.2 … 0.6 s: 22 whole cycles of 55 Hz
    on, lo, hi = goertzel(w, 55.0), goertzel(w, 50.0), goertzel(w, 60.0)
    if on < 10 * max(lo, hi):
        raise Failure(f"not at 55 Hz: {on:.4f} against {lo:.4f} / {hi:.4f}")
    start, end = rms(y[2400:7200]), rms(y[SR - 9600:SR - 4800])
    if not end < start * 0.7:
        raise Failure(f"no decay: {start:.4f} then {end:.4f}")
    return f"55 Hz {on:.3f} (50/60 Hz {lo:.4f}/{hi:.4f}); rms {start:.3f} → {end:.3f}"


CHECKS.append(("808_is_tuned", check_808_is_tuned))


def check_guitar_plucked(binpath):
    """REQ-guitar-1/2 (P1), (GT1), (GT2), (GT4): the registry's guitar plucked on A2 at a fifth of its string — it sounds
    at 110 Hz; its partials fall as |sin(nπ/5)|/n, so the 5th (550 Hz) is missing between a sounding 4th and 6th and the
    2nd over the 1st reads |sin(2π/5)|/(2·sin(π/5)) = 0.809 (to 10 %: the pick's roll-off and the decay are in it); it
    rings down; a palm mute of 0.5 is at least 20 dB under it a second on."""
    y = render(binpath, "guitar", 0)
    w = y[2400:2400 + 24000]  # 0.05 … 0.55 s: 55 whole cycles of 110 Hz
    f1, f2, f4, f5, f6 = (goertzel(w, 110.0 * k) for k in (1, 2, 4, 5, 6))
    lo, hi = goertzel(w, 100.0), goertzel(w, 120.0)
    if f1 < 10 * max(lo, hi):
        raise Failure(f"not at 110 Hz: {f1:.4f} against {lo:.4f} / {hi:.4f}")
    if f5 > 0.02 * min(f4, f6):
        raise Failure(f"the 5th not missing: {f5:.5f} against the 4th {f4:.4f} and the 6th {f6:.4f}")
    if abs(f2 / f1 - 0.809) > 0.081:
        raise Failure(f"the 2nd over the 1st {f2 / f1:.3f}, not 0.809")
    start, later = rms(y[2400:7200]), rms(y[SR:SR + 4800])
    if not later < start * 0.7:
        raise Failure(f"no decay: {start:.4f} then {later:.4f}")
    muted = rms(render(binpath, "guitar", 1)[SR:SR + 4800])
    if not muted < later * 0.1:
        raise Failure(f"the palm mute did not shorten it: {muted:.5f} against {later:.5f}")
    return (f"110 Hz {f1:.3f} (100/120 Hz {lo:.4f}/{hi:.4f}); 2nd/1st {f2 / f1:.3f}; the 5th {f5:.5f} under the 4th "
            f"{f4:.4f} and the 6th {f6:.4f}; rms {start:.3f} → {later:.3f}, muted {muted:.5f}")


CHECKS.append(("guitar_plucked", check_guitar_plucked))


def check_multiband_bands(binpath):
    """REQ-fx-multiband-1 (MB1)–(MB4): 60 Hz and 5 kHz, 0.25 each — at 1:1 the bands sum flat (each tone within
    0.02 dB); the low band at −30 dB, 4:1, the 60 Hz is what (C1)–(C4) make of its low band, computed here from the
    formulas (its LR4 part |LP| = 1/(1 + u⁴), u = 60/200, through the detector; the mid band's |HP| = u⁴/(1 + u⁴) in
    phase, uncut) to 0.1 dB, and the 5 kHz untouched."""
    flat = render(binpath, "multiband", 0)[SR // 2:]
    squeezed = render(binpath, "multiband", 1)[SR // 2:]
    w = len(flat) - len(flat) % 800  # whole cycles of 60 Hz and 5 kHz
    a60, a5k = goertzel(flat[:w], 60.0), goertzel(flat[:w], 5000.0)
    d60, d5k = 20 * math.log10(a60 / 0.25), 20 * math.log10(a5k / 0.25)
    if abs(d60) > 0.02 or abs(d5k) > 0.02:
        raise Failure(f"not flat at 1:1: 60 Hz {d60:+.3f} dB, 5 kHz {d5k:+.3f} dB")
    # the low band alone through (C1)–(C4): attack 10 ms, release 150 ms (the registry's defaults)
    u4 = (60.0 / 200.0) ** 4
    lp, hp = 1.0 / (1.0 + u4), u4 / (1.0 + u4)
    a, r = math.exp(-1.0 / (0.010 * SR)), math.exp(-1.0 / (0.150 * SR))
    env, model = 0.0, []
    for n in range(SR + SR // 2):
        x = 0.25 * lp * math.sin(2 * math.pi * 60.0 * n / SR)
        lvl = abs(x)
        env = (a if lvl > env else r) * (env - lvl) + lvl
        cut = max(0.0, 20 * math.log10(env + 1e-9) + 30.0) * 0.75
        model.append(x * 10 ** (-cut / 20) + 0.25 * hp * math.sin(2 * math.pi * 60.0 * n / SR))
    want = goertzel(model[SR // 2:][:w], 60.0)
    got, kept = goertzel(squeezed[:w], 60.0), goertzel(squeezed[:w], 5000.0)
    off, k5 = 20 * math.log10(got / want), 20 * math.log10(kept / 0.25)
    if abs(off) > 0.1 or abs(k5) > 0.02:
        raise Failure(f"60 Hz at {20 * math.log10(got / 0.25):.2f} dB, the formulas say {20 * math.log10(want / 0.25):.2f}; 5 kHz {k5:+.3f} dB")
    return f"flat {d60:+.3f} / {d5k:+.3f} dB; squeezed 60 Hz {20 * math.log10(got / 0.25):.2f} dB (formulas {20 * math.log10(want / 0.25):.2f}), 5 kHz {k5:+.3f}"


CHECKS.append(("multiband_bands", check_multiband_bands))


def check_gate_curve(binpath):
    """REQ-fx-gate-1 (GT1)–(GT5): a 1 kHz square at −20 dBFS, then −50 — the loud passes at 0 dB (0.05); 2:1, the
    quiet comes out (−50 − (−40))·(2 − 1) = 10 dB lower still (0.15 dB: 33 LSB in 16 bits, a step 0.26 dB); as a gate
    (100:1, 80 dB of range) the quiet is gone — under one 16-bit step."""
    fund = 4 / math.pi
    quiet = 10 ** (-50 / 20)
    exp = render(binpath, "gate", 2)
    gate = render(binpath, "gate", 100)
    loud = 20 * math.log10(goertzel(exp[4800:24000], 1000.0) / (fund * 0.1))
    tail = exp[72000:]  # 1.5 s after the fall: its release long settled
    expd = 20 * math.log10(goertzel(tail, 1000.0) / (fund * quiet))
    shut = max(abs(v) for v in gate[72000:])
    if abs(loud) > 0.05:
        raise Failure(f"the loud part moved {loud:+.3f} dB")
    if abs(expd + 10.0) > 0.15:
        raise Failure(f"2:1, 10 dB under: {expd:.2f} dB (want −10)")
    if shut > 1.0 / 32767:
        raise Failure(f"the gate leaks {shut:.6f}")
    return f"loud {loud:+.3f} dB; 2:1 10 dB under: {expd:.2f} dB; gated peak {shut * 32767:.0f} LSB"


CHECKS.append(("gate_curve", check_gate_curve))

def check_transient_follows_its_closed_forms(binpath):
    """REQ-fx-transient-1 (TS6): a 1 kHz square (|x| steady, so every sample shows the gain) — attack +100 % out of
    silence, and sustain +100 % on a 20 dB fall: the gain each sample of the first 100 ms is the closed forms' (written
    here from the README, not from the code), limited at 24 dB, to 0.02 dB (16 bits: 655 and 819 LSB)."""
    def p(ms):
        return math.exp(-1.0 / (ms * SR / 1000.0))
    af, rf, as_, rs, eps = p(1.0), p(100.0), p(30.0), p(1000.0), 1e-5
    rise = render(binpath, "transient", 0)
    fall = render(binpath, "transient", 1)
    worst_a = worst_s = 0.0
    for n in range(0, 4800):
        l = 0.02
        ef = l * (1 - af ** (n + 1))
        er = l * ((1 - as_ ** (n + 1)) - (1 - as_) * af * (as_ ** (n + 1) - af ** (n + 1)) / (as_ - af))
        want = min(24.0, 20 * math.log10((ef + eps) / (er + eps)))
        got = 20 * math.log10(abs(rise[4800 + n]) / l)
        worst_a = max(worst_a, abs(got - want))
        d, lo = 0.25 - 0.025, 0.025
        u = d * rf ** (n + 1)
        v = d * (rs ** (n + 1) + rf * (1 - rs) * (rs ** (n + 1) - rf ** (n + 1)) / (rs - rf))
        want = min(24.0, 20 * math.log10((lo + v + eps) / (lo + u + eps)))
        got = 20 * math.log10(abs(fall[24000 + n]) / lo)
        worst_s = max(worst_s, abs(got - want))
    if worst_a > 0.02 or worst_s > 0.02:
        raise Failure(f"off the closed forms: the rise by {worst_a:.3f} dB, the fall by {worst_s:.3f} dB")
    at10 = 20 * math.log10(abs(rise[4800 + 480]) / 0.02)
    at100 = 20 * math.log10(abs(fall[24000 + 4800 - 1]) / 0.025)
    return f"rise +{at10:.2f} dB at 10 ms, fall +{at100:.2f} dB at 100 ms; off the closed forms by {worst_a:.4f} / {worst_s:.4f} dB"


CHECKS.append(("transient_follows_its_closed_forms", check_transient_follows_its_closed_forms))

def check_deesser_shelves_the_band(binpath):
    """REQ-fx-deesser-1 (DE4)–(DE5): a voice (1 kHz) and its sibilance (10 kHz), cut its 6 dB range — split, each comes
    out |H| of the RBJ high shelf at 6 kHz, −6 dB (the cookbook's formulas, written here), to 0.05 dB; wide, both 6 dB
    down."""
    def shelf_db(f0, gain_db, f, q=1 / math.sqrt(2)):
        a = 10 ** (gain_db / 40)
        w0 = 2 * math.pi * f0 / SR
        cw, al = math.cos(w0), math.sin(w0) / (2 * q)
        sq = 2 * math.sqrt(a) * al
        b = [a * ((a + 1) + (a - 1) * cw + sq), -2 * a * ((a - 1) + (a + 1) * cw), a * ((a + 1) + (a - 1) * cw - sq)]
        den = [(a + 1) - (a - 1) * cw + sq, 2 * ((a - 1) - (a + 1) * cw), (a + 1) - (a - 1) * cw - sq]
        z = cmath.exp(-1j * 2 * math.pi * f / SR)
        return 20 * math.log10(abs((b[0] + b[1] * z + b[2] * z * z) / (den[0] + den[1] * z + den[2] * z * z)))
    split = render(binpath, "deesser", 0)[SR // 2:]
    wide = render(binpath, "deesser", 1)[SR // 2:]
    out = {}
    for name, y in (("split", split), ("wide", wide)):
        out[name] = [20 * math.log10(goertzel(y, f) / 0.25) for f in (1000.0, 10000.0)]
    want = [shelf_db(6000.0, -6.0, f) for f in (1000.0, 10000.0)]
    if any(abs(g - w) > 0.05 for g, w in zip(out["split"], want)):
        raise Failure(f"split: {out['split'][0]:.3f} / {out['split'][1]:.3f} dB, the shelf says {want[0]:.3f} / {want[1]:.3f}")
    if any(abs(g + 6.0) > 0.05 for g in out["wide"]):
        raise Failure(f"wide: {out['wide'][0]:.3f} / {out['wide'][1]:.3f} dB, want −6")
    return (f"split: voice {out['split'][0]:+.3f} dB, sibilance {out['split'][1]:+.3f} (the shelf {want[0]:+.3f} / {want[1]:+.3f}); "
            f"wide: {out['wide'][0]:+.3f} / {out['wide'][1]:+.3f}")


CHECKS.append(("deesser_shelves_the_band", check_deesser_shelves_the_band))

def check_saturator_harmonics(binpath):
    """REQ-fx-saturator-1 (SA1)–(SA4): a 1 kHz sine at 0.7 driven 6 dB through each curve — its fundamental and 3rd
    harmonic (and the tube's 2nd) are the curve's Fourier series, summed here from the README's formulas, to 0.05 dB."""
    k = 10 ** (6 / 20)
    b = 0.25
    curves = {
        0: lambda u: math.tanh(u),
        1: lambda u: max(-1.0, min(1.0, u)),
        2: lambda u: (math.tanh(u + b) - math.tanh(b)) / (1 - math.tanh(b) ** 2),
        3: lambda u: math.sin(math.pi * u / 2),
    }
    worst, said = 0.0, []
    for c, f in curves.items():
        y = render(binpath, "saturator", c)[SR // 2:]
        for h in ((1, 2, 3) if c == 2 else (1, 3)):
            re = im = 0.0
            for j in range(2048):
                th = 2 * math.pi * j / 2048
                v = f(k * 0.7 * math.sin(th))
                re += v * math.cos(h * th)
                im += v * math.sin(h * th)
            want = 2 * math.hypot(re, im) / 2048
            got = goertzel(y, 1000.0 * h)
            off = abs(20 * math.log10(got / want))
            worst = max(worst, off)
            if off > 0.05:
                raise Failure(f"curve {c}, harmonic {h}: {20 * math.log10(got):.2f} dB, its series {20 * math.log10(want):.2f}")
        said.append(f"{c}: 3rd {20 * math.log10(goertzel(y, 3000.0) / goertzel(y, 1000.0)):.1f} dB")
    return "; ".join(said) + f" — off the series by {worst:.4f} dB at most"


CHECKS.append(("saturator_harmonics", check_saturator_harmonics))


def check_bitcrusher_grid_and_hold(binpath):
    """REQ-fx-bitcrusher-1 (BC1)–(BC2): 6 bits at 8 kHz — every sample on the grid k/32 (to a 16-bit step), each value
    held exactly 6 samples."""
    y = render(binpath, "bitcrusher", 0)
    off = max(abs(v * 32 - round(v * 32)) / 32 for v in y)
    runs, run = [], 1
    for i in range(1, len(y)):
        if y[i] == y[i - 1]:
            run += 1
        else:
            runs.append(run)
            run = 1
    inner = runs[1:]
    if off > 1.5 / 32767:
        raise Failure(f"off the 6-bit grid by {off * 32767:.2f} LSB")
    if any(r % 6 for r in inner):
        raise Failure(f"held {sorted(set(inner))} samples, not 6")
    return f"on the grid to {off * 32767:.2f} LSB; held {sorted(set(inner))} samples"


CHECKS.append(("bitcrusher_grid_and_hold", check_bitcrusher_grid_and_hold))

def check_phaser_notches(binpath):
    """REQ-fx-phaser-1 (PH5): still, 4 stages at 1 kHz, mix ½ — the two notches f_k = (fs/π)·atan(t·tan(π(2k+1)/8)),
    computed here, are gone (under −60 dB in 16 bits); the break frequency passes at 0 dB (0.05)."""
    t = math.tan(math.pi * 1000.0 / SR)
    f = [SR / math.pi * math.atan(t * math.tan(math.pi * (2 * k + 1) / 8)) for k in (0, 1)]
    y = render(binpath, "phaser", 0)[SR // 2:]
    w = [0.5 - 0.5 * math.cos(2 * math.pi * i / len(y)) for i in range(len(y))]  # Hann: the 1 kHz kept out of the notches

    def hann_amp(fk):
        om = 2 * math.pi * fk / SR
        re = sum(v * wi * math.cos(om * i) for i, (v, wi) in enumerate(zip(y, w)))
        im = sum(v * wi * math.sin(om * i) for i, (v, wi) in enumerate(zip(y, w)))
        return 2 * math.hypot(re, im) / sum(w)
    n0, n1 = (20 * math.log10(max(hann_amp(fk), 1e-12) / 0.3) for fk in f)
    peak = 20 * math.log10(hann_amp(1000.0) / 0.3)
    if n0 > -60 or n1 > -60:
        raise Failure(f"notches at {f[0]:.1f} / {f[1]:.1f} Hz only {n0:.1f} / {n1:.1f} dB")
    if abs(peak) > 0.05:
        raise Failure(f"the break frequency at {peak:+.3f} dB")
    return f"notches {f[0]:.1f} Hz {n0:.1f} dB, {f[1]:.1f} Hz {n1:.1f} dB; 1 kHz {peak:+.3f} dB"


CHECKS.append(("phaser_notches", check_phaser_notches))


def check_shaper_on_the_grid(binpath):
    """REQ-fx-shaper-1 (SH1)–(SH5), REQ-device-12: a square a sixteenth long at 128 bpm — every first half of each
    5625-sample cycle silent (under −80 dB), every second half the sine whole (0.354 rms, within 0.05 dB), all 2 s."""
    y = render(binpath, "shaper", 0)
    cyc, half, worst_closed, worst_open = 5625, 2812, -999.0, 0.0
    for k in range(int(len(y) / cyc) - 1):
        a = k * cyc
        closed = y[a + 8:a + half - 8]
        opened = y[a + half + 8:a + cyc - 8]
        rc = math.sqrt(sum(v * v for v in closed) / len(closed))
        ro = math.sqrt(sum(v * v for v in opened) / len(opened))
        worst_closed = max(worst_closed, 20 * math.log10(max(rc, 1e-9) / 0.3536))
        worst_open = max(worst_open, abs(20 * math.log10(max(ro, 1e-9) / 0.3536)))
    if worst_closed > -80 or worst_open > 0.05:
        raise Failure(f"closed halves up to {worst_closed:.1f} dB, open halves {worst_open:.3f} dB off")
    return f"{int(len(y) / cyc) - 1} sixteenths: closed ≤ {worst_closed:.1f} dB, open within {worst_open:.3f} dB"


CHECKS.append(("shaper_on_the_grid", check_shaper_on_the_grid))


def check_vowel_formants(binpath):
    """REQ-fx-vowel-1 (VW1)–(VW4): a 110 Hz tone rich in harmonics through A then I — the filter's gain at its 7th
    harmonic (770 Hz, by A's first formant) at least 10 dB over its gain at the 21st (2310 Hz, I's second) at A, and the
    other way at I: the formants moved."""
    def harm(y, hz):
        y = y[len(y) // 2:]
        om = 2 * math.pi * hz / SR
        re = sum(v * math.cos(om * i) for i, v in enumerate(y))
        im = sum(v * math.sin(om * i) for i, v in enumerate(y))
        return 20 * math.log10(max(2 * math.hypot(re, im) / len(y), 1e-12))
    a, i = render(binpath, "vowel", 0), render(binpath, "vowel", 2)
    # the filter's GAIN at each harmonic: what came out against what went in (the k-th harmonic 0.3/k)
    g = lambda y, k: harm(y, 110 * k) - 20 * math.log10(0.3 / k)
    a7, a21, i7, i21 = g(a, 7), g(a, 21), g(i, 7), g(i, 21)
    if a7 - a21 < 10 or i21 - i7 < 10:
        raise Failure(f"A: 770 Hz {a7:.1f}, 2310 Hz {a21:.1f} dB; I: 770 Hz {i7:.1f}, 2310 Hz {i21:.1f} dB (gains)")
    return f"A passes 770 Hz {a7 - a21:.1f} dB over 2310; I passes 2310 Hz {i21 - i7:.1f} dB over 770"


CHECKS.append(("vowel_formants", check_vowel_formants))

def check_flanger_comb(binpath):
    """REQ-fx-flanger-1 (FL4): still at 1 ms (48 samples), feedback 0.6, mix ½ — each tone (300, 500, 1000, 1700 Hz)
    comes out |(1 − m) + m·e^(−jωD)/(1 − fb·e^(−jωD))| of itself, the comb computed here, to 0.05 dB (whole
    cycles of each in the window)."""
    y = render(binpath, "flanger", 0)[SR // 2:]
    worst, said = 0.0, []
    for f in (300.0, 500.0, 1000.0, 1700.0):
        z = cmath.exp(-1j * 2 * math.pi * f * 48 / SR)
        want = 20 * math.log10(abs(0.5 + 0.5 * z / (1 - 0.6 * z)))
        got = 20 * math.log10(goertzel(y, f) / 0.2)
        worst = max(worst, abs(got - want))
        said.append(f"{f:.0f} Hz {got:+.2f}")
        if abs(got - want) > 0.05:
            raise Failure(f"{f:.0f} Hz at {got:+.3f} dB, the comb says {want:+.3f}")
    return ", ".join(said) + f" dB — off the comb by {worst:.4f}"


CHECKS.append(("flanger_comb", check_flanger_comb))

def check_imager_mid_side(binpath):
    """REQ-fx-imager-1 (IM1)–(IM4): mono below 120 Hz, width 150 % — 50 Hz in the left only: its side the Linkwitz-Riley
    high-pass's |HP|² (the cookbook's Butterworth, written here) times 1.5, its mid whole; 2 kHz, 0.3 left and 0.2 right:
    its mid 0.25, its side 1.5 × 0.05 (the all-pass leaves the two in phase: the side read in phase with the mid's sign).
    Each to 0.05 dB."""
    def hp_sq(f0, f, q=1 / math.sqrt(2)):
        w0 = 2 * math.pi * f0 / SR
        cw, al = math.cos(w0), math.sin(w0) / (2 * q)
        b = [(1 + cw) / 2, -(1 + cw), (1 + cw) / 2]
        a = [1 + al, -2 * cw, 1 - al]
        z = cmath.exp(-1j * 2 * math.pi * f / SR)
        return abs((b[0] + b[1] * z + b[2] * z * z) / (a[0] + a[1] * z + a[2] * z * z)) ** 2
    L = render(binpath, "imager", 0)[SR // 2:]
    R = render(binpath, "imager", 1)[SR // 2:]
    M = [(l + r) / 2 for l, r in zip(L, R)]
    S = [(l - r) / 2 for l, r in zip(L, R)]
    checks = [
        ("50 Hz side", goertzel(S, 50.0), 0.25 * hp_sq(120.0, 50.0) * 1.5),
        ("50 Hz mid", goertzel(M, 50.0), 0.25),
        ("2 kHz mid", goertzel(M, 2000.0), 0.25),
        ("2 kHz side", goertzel(S, 2000.0), 0.05 * hp_sq(120.0, 2000.0) * 1.5),
    ]
    said = []
    for name, got, want in checks:
        off = 20 * math.log10(got / want)
        said.append(f"{name} {20 * math.log10(got):.2f} dB")
        if abs(off) > 0.05:
            raise Failure(f"{name}: {20 * math.log10(got):.3f} dB, want {20 * math.log10(want):.3f}")
    return "; ".join(said)


CHECKS.append(("imager_mid_side", check_imager_mid_side))

def check_convolution_echo(binpath):
    """REQ-fx-convolution-1 (CV2), (CV6): a response of an impulse and half of one 100 ms on, made unit energy
    (÷ √1.25); a click of 0.8 at 0.1 s — heard 256 samples late at 0.8/√1.25, and again 4800 later at half that; the
    rest silent (to a 16-bit step)."""
    y = render(binpath, "convolution", 0)
    g = 1 / math.sqrt(1.25)
    first, echo = 4800 + 256, 4800 + 256 + 4800
    a, b = y[first], y[echo]
    rest = max(abs(v) for i, v in enumerate(y) if i not in (first, echo))
    if abs(a - 0.8 * g) > 1.5 / 32767 or abs(b - 0.4 * g) > 1.5 / 32767:
        raise Failure(f"the click {a:.5f} at {first}, the echo {b:.5f} at {echo}; want {0.8 * g:.5f}, {0.4 * g:.5f}")
    if rest > 1.5 / 32767:
        raise Failure(f"something else sounds: {rest:.5f}")
    return f"the click {a:.4f} at sample {first}, its echo {b:.4f} at {echo} (0.8 and 0.4 ÷ √1.25); elsewhere silent"


CHECKS.append(("convolution_echo", check_convolution_echo))

def check_pitch_moves_a_tone(binpath):
    """REQ-fx-pitch-1 (PS1)–(PS3): a 440 Hz sine moved +7 and −5 semitones — its strongest frequency, read from zero
    crossings over the last half second, is 440·2^(st/12) to 0.5 % (a crossing more or less is 2 Hz); 0 st: 440."""
    said = []
    for st in (7, -5, 0):
        y = render(binpath, "pitch", st)[SR // 2:]
        want = 440.0 * 2 ** (st / 12)
        got = rising_zero_crossings(y) / (len(y) / SR)
        said.append(f"{st:+d} st {got:.1f} Hz (want {want:.1f})")
        if abs(got / want - 1) > 0.005:
            raise Failure(f"{st:+d} st: {got:.2f} Hz, want {want:.2f}")
    return "; ".join(said)


CHECKS.append(("pitch_moves_a_tone", check_pitch_moves_a_tone))

def check_vocoder_speaks_through_the_carrier(binpath):
    """REQ-fx-vocoder-1 (VO2)–(VO4): a 1 kHz modulator through a 110 Hz sawtooth carrier (the key) — while it sounds,
    the saw's harmonic in the modulator's band (990 Hz) stands 20 dB over its harmonics far from it (110, 4400 Hz);
    after it stops, its last 25 ms (4.5 … 5 release constants on: e^−4.5 = −39 dB) are 35 dB down."""
    y = render(binpath, "vocoder", 0)
    on = y[6000:12000]
    near = goertzel(on, 990.0)
    far = max(goertzel(on, 110.0), goertzel(on, 4400.0))
    quiet = max(abs(v) for v in y[24000 - 1200:24000])
    loud = max(abs(v) for v in on)
    if 20 * math.log10(near / far) < 20 or 20 * math.log10(max(quiet, 1e-9) / loud) > -35:
        raise Failure(f"990 Hz {20 * math.log10(near):.1f} dB, far {20 * math.log10(far):.1f}; after {20 * math.log10(max(quiet, 1e-9) / loud):.1f} dB")
    return f"990 Hz {20 * math.log10(near / far):.1f} dB over 110 / 4400 Hz; stopped: {20 * math.log10(max(quiet, 1e-9) / loud):.1f} dB"


CHECKS.append(("vocoder_speaks_through_the_carrier", check_vocoder_speaks_through_the_carrier))

def check_tuner_names_the_note(binpath):
    """REQ-tuner-1 (Y6): sawtooths at 446 Hz and 98 Hz — the tuner reads each to 0.5 cent (a sine reads to 0.06; a
    sawtooth's thirty harmonics bend the parabola's fit a little), the note and the cents the formula gives (446: A4 =
    69, +23.45 ct; 98: G2 = 43, +0.02 ct — computed here)."""
    said = []
    for hz in (446.0, 98.0):
        out = os.path.join(tempfile.gettempdir(), f"arstro_tuner_{hz}.wav")
        r = subprocess.run([binpath, "tuner", out, str(hz)], capture_output=True, text=True)
        if r.returncode != 0:
            raise Failure("render 'tuner' failed: " + r.stderr)
        got = dict(kv.split("=") for kv in r.stdout.split())
        f, note, cents = float(got["frequency"]), float(got["note"]), float(got["cents"])
        s = 12 * math.log2(hz / 440.0)
        want_note, want_cents = 69 + round(s), 100 * (s - round(s))
        off = 1200 * math.log2(f / hz)
        said.append(f"{hz:.0f} Hz → {f:.3f} Hz, note {note:.0f}, {cents:+.2f} ct")
        if abs(off) > 0.5 or note != want_note or abs(cents - want_cents) > 0.5:
            raise Failure(f"{hz} Hz read {f:.4f} Hz, note {note:.0f} {cents:+.2f} ct; want note {want_note} {want_cents:+.2f} ct")
    return "; ".join(said)


CHECKS.append(("tuner_names_the_note", check_tuner_names_the_note))

def main():
    binpath = os.path.join(tempfile.gettempdir(), "arstro_render_harness")
    try:
        build_harness(binpath)
    except Failure as e:
        print(f"[BUILD] FAIL\n{e}")
        return 1

    failed = 0
    for name, fn in CHECKS:
        try:
            detail = fn(binpath)
            print(f"[PASS] {name} ({detail})")
        except Failure as e:
            failed += 1
            print(f"[FAIL] {name}: {e}")
        except Exception as e:  # noqa
            failed += 1
            print(f"[FAIL] {name}: unexpected {type(e).__name__}: {e}")

    print(f"\n{len(CHECKS)} checks, {failed} failed")
    return 0 if failed == 0 else 1


def check_analog_supersaw_and_ladder(binpath):
    """The registry's analog synth: seven voices where Szabo's JP-8000 numbers put them (A6)–(A7), and a ladder that
    sings at its cutoff (A11) — REQ-analog-2, -3, -6."""
    y = render(binpath, "analog", 0)[9600:9600 + 65536]
    n = len(y)

    def level(hz):
        re = im = 0.0
        for i, v in enumerate(y):
            w = 0.5 - 0.5 * math.cos(2 * math.pi * i / n)
            a = 2 * math.pi * hz * i / SR
            re += w * v * math.cos(a)
            im += w * v * math.sin(a)
        return 4 * math.hypot(re, im) / n

    x = 0.9  # the detune knob the harness sets
    coeffs = [10028.7312891634, -50818.8652045924, 111363.4808729368, -138150.6761080548, 106649.6679158292,
              -53046.9642751875, 17019.9518580080, -3425.0836591318, 404.2703938388, -24.1878824391, 0.6717417634,
              0.0030115596]
    curve = 0.0
    for c in coeffs:
        curve = curve * x + c
    offsets = [-0.11002313, -0.06288439, -0.01952356, 0.0, 0.01991221, 0.06216538, 0.10745242]
    voices = [level(440.0 * (1 + o * curve)) for o in offsets]
    gap = level(440.0 * (1 + 0.5 * (offsets[5] + offsets[6]) * curve))
    over = 20 * math.log10(min(voices) / max(gap, 1e-12))
    if over < 30:
        raise Failure(f"the weakest of seven voices is only {over:.1f} dB over the gap between two")
    sing = _pitch(render(binpath, "analog", 1)[48000:])
    if abs(sing - 1000.0) > 10.0:
        raise Failure(f"the ladder sings at {sing:.1f} Hz, its cutoff is 1000 Hz")
    return f"seven voices {over:.1f} dB over the gap between two; the ladder sings at {sing:.1f} Hz"


CHECKS.append(("analog_supersaw_and_ladder", check_analog_supersaw_and_ladder))


if __name__ == "__main__":
    sys.exit(main())
