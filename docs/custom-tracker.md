# Custom eye tracker: how it works

Technical notes on the **Custom** tracker (SteamVR 2.19.5 and 2.19.7). For user-facing info and headline
accuracy numbers, see the [README](../README.md).

## Overview

Valve's tracker (`eyetracking`) does four things on every camera frame (both eyes, 400×400 IR):

1. Valve's network runs on the DSP. Per eye it outputs 11 floats: 3D gaze direction (`[0..2]`), its 3 variances (`[3..5]`),
   2D undistorted normalized pupil position (`[6..7]`), 2 pupil variances (`[8..9]`), and eye openness (`[10]`).
2. A per-eye KL gate drops unreliable frames (such as blinks).
3. A 7-state UKF per eye produces gaze directions, and Valve's in-memory self/click calibration (`ETCalibSolve`) is
   applied on top.
4. The result is copied into `/dev/shm/eye-server.mmap`. `vrserver` (`driver_cv.so`) reads it and forwards it to
   OpenXR, OpenVR, and foveated streaming.

The Custom tracker keeps step 1 and overwrites the gaze fields of the record before `vrserver` sees them. Steps 2 and 3
still run as fallback, and everything else is unchanged: same process, same cameras, same consumers.

```mermaid
flowchart LR
    cam["Eye cameras"]
    dsp["Valve DSP net"]
    gate["Gate hook"]
    slow["Slow tier (3.6 Hz, DMA RO)"]
    valve["Valve UKF + self-cal"]
    fast["Fast tier (per frame)"]
    pub["Publish hook (One-Euro)"]
    vr["vrserver (mmap)"]

    cam --> dsp --> gate
    cam -- "dsp_service" --> slow
    gate -- "network ring" --> slow
    gate --> fast
    slow -- "seqlock (E, poff)" --> fast
    gate -. "fallback" .-> valve -.-> pub
    fast -- "seqlock" --> pub
    pub -- "overwrite gaze" --> vr
```

## Injection

- **Launch:** `frame-eyecal-tracker.sh` (user service `frame-eyecal-tracker.service`) saves the running tracker's
  `environ`, `cmdline`, and `vrserver` PID under `$XDG_RUNTIME_DIR/frame-eyecal-tracker/`, stops Valve's tracker via
  `start_eyetracking.sh stop`, and relaunches the same binary with `LD_PRELOAD=frame_eyecal_shim.so`, pinned to the
  little Cortex-A520 cores (`taskset -c 0,1`), in a detached systemd user scope (`systemd-run --user --scope`). The
  shim constructor clears `LD_PRELOAD` so child helpers do not inherit it. No system files are modified.
- **Watchdog (every 3 s):** swaps again if SteamVR restarts Valve's tracker (after stock settles), runs `--sync-rate`
  after swaps, and keeps the `--recentre` overlay running. Stops ours if `vrserver` exits or if another tracker runs
  alongside ours. Three swaps in 10 min pause the watchdog for 10 min. Leaves alone any tracker with another tool's
  `LD_PRELOAD` or a SteamVR outside `/opt/steamvr`.
- **Version lock:** the app (`--tracker-check`) and shim use the same list of exact GNU build IDs in
  [tracker_builds.h](../shim/tracker_builds.h). Both supported builds share the layout below. The shim also checks
  the first 16 bytes of the hooked function, and the version word (`5`) and size (`>= 0x157 + 0xebc`) of
  `eye-server.mmap`. On mismatch, Valve's output passes through unchanged.
- **Gate hook:** the first 4 instructions (16 bytes) of Valve's per-eye gate (`0xf0958`) are copied to an executable
  trampoline (with a jump back to `+0x10`), and `0xf0958` is patched to jump to `gate_hook`, which calls the trampoline
  and returns Valve's result unchanged. At the right-eye call site (`0x10f4e4`), the 2nd argument `v` points to
  `obj + 0x44`, exposing the frame struct (`+0x00` `f64` `CLOCK_MONOTONIC_RAW` camera time, `+0x0c` left 11 floats,
  `+0x38` right 11 floats). The fast tier runs once per frame from there.
- **Publish hook:** interposes `pthread_mutex_unlock`. Valve copies each record to `mmap+0x157` (size `0xebc`) under
  the S2C mutex (`mmap+0x08`) and increments the counter at `mmap+0x38`. When that mutex unlocks after a counter
  increment, the shim overwrites the gaze fields before unlocking: per-eye directions at record offsets `+13/+25` and
  `+73/+85`, and the fused fixation point in metres at `+61` (used by OpenXR and foveated streaming). Variances,
  openness, and timestamp stay Valve's. Lazy mmap lookup/rescan and 1 Hz config polling run *after* the unlock so
  waiters do not stall.
- **Fallback:** if the newest custom gaze is older than `0.25 s` or out of bounds, Valve's record passes through
  unchanged. With no calibration for the current lens setting, `active.conf` sets `id none` and Valve's tracker runs as
  Standard (including click calibration).

## Slow tier: 3D eye position (`geo_live.h`, `geo_reader.h`, `geo_model.h`)

Runs on a dedicated thread at `nice 10`. Maps the 16 MB eye-camera buffer read-only from `dsp_service` (abstract socket
`dsp_service`, fd via `SCM_RIGHTS`, peer must be `uid 0`). The mapping must never be written: writes cause Valve's
tracker to skip frames. Because DMA writes bypass CPU caches, the thread invalidates cache lines (`dc civac` + `dsb ish`)
before reading slot headers or image rows (8 slots: 4 right, 4 left; 64 B header + 400×400 at 512 B stride) and
re-checks each slot timestamp after copying to reject torn frames.

It grabs the newest right frame and nearest left frame (left rows are flipped) at **3.6 pairs/s**. Rate rises to
**14.4 pairs/s** for a **2 s burst** on a new wear or whenever either eye jumps `> 1 mm`, and during calibration
capture. Each frame is matched to Valve's network ring (`t_cam − 8.85 ms` on `CLOCK_MONOTONIC_RAW`).

**Reader** (`geo_reader.h`, ~7 ms per eye / ~14 ms per pair on the little cores; 13–18 ms depending on camera rate):
- **Coarse pupil:** single-pass union-find over a blurred threshold sweep picks the highest-contrast compact dark blob
  and fills internal glint holes, searching near the previous pupil before falling back to the full ROI.
- **Glints:** separable 7×7 grey top-hat around the pupil picks the heaviest mostly-vertical spot pair within plausible
  spacing, enforcing a minimum spot weight to reject lens-insert reflections.
- **Pupil ellipse:** 72 radial edge rays (masking bright glint pixels) + RANSAC ellipse fit, refined once on the fitted
  ellipse; frames with low contrast or extreme flattening are rejected.

**Model** (`geo_model.h`, per eye, camera frame):
- Factory camera intrinsics, distortion, and head pose come from `/persist/eyetracking.json`.
- The two IR LED positions are fixed head-frame constants (`kLed` in `custom_fit.cpp`, fitted on lab bare runs and
  mirrored in x for the left eye).
- Eye constants: cornea radius `7.8 mm`, pupil plane `4.2 mm` from cornea centre, cornea centre `5.7 mm` from eye
  centre, refractive index `1.3375`.
- Per frame with a glint pair:
  1. Gauss-Newton solves cornea centre `c` reflecting both LEDs to the glints (high-residual fits are rejected).
  2. Refracting the pupil ray at the cornea gives the optical axis `o`.
  3. Eye centre estimate `Ei = c − 5.7·o − (f(o) − mu)·B` (quadratic in `o`, calibrated to remove gaze-dependent model
     bias).
- **Eye position `E`:** median of `Ei` over the last **10 s**, plus median axis `o0`. Moves only when the headset shifts
  on the face.
- **Slip detector:** compares a short recent median (~1.2 s) against the 10 s window, with `z` down-weighted. Either eye
  moving `> 1 mm` starts the 2 s burst; **both** eyes moving `> 1 mm` restart both windows at the jump. Single-eye
  spikes were settled false alarms, so one eye alone never restarts the window.
- **New wear:** cameras pause `> 1 s` beyond one sample period (with an idle tick, i.e. SteamVR standby from the
  proximity sensor) or `CLOCK_BOOTTIME − CLOCK_MONOTONIC_RAW` jumps `> 1 s` (suspend). Resets `E` and pupil offsets,
  increments the wear counter, and starts a 2 s burst. Fast reseats without standby are handled by the slip detector.
- **Pupil offset (`poff`):** reader ellipse centre minus Valve's network pupil (projected through factory distortion
  into upright pixels), as the median of the last **3** open reads.

The snapshot (`G`, `E`, `o0`, `diam`, `poff`, validity flags, `wear`) is published to the fast tier via a seqlock.

## Fast tier: per-frame gaze (`tier.h`, `euro.h`)

Runs inside the gate hook (~30–40 µs per frame for both eyes on the little cores).

**Per eye:**
1. Valve's network pupil `[6..7]` is projected to distorted pixels, shifted by `poff`, and undistorted back to a ray.
2. With `E` fixed, Gauss-Newton from `o0` solves the optical axis `o` whose refracted pupil ray hits the pupil plane
   (high-misfit solves are rejected).
3. `o` is rotated into head frame; the calibrated map (quadratic in axis yaw/pitch plus a pupil-diameter term) maps it
   to gaze direction from the cornea centre `ch`, covering the visual-axis offset and pupil-size shift.

**Binocular fusion and output:**
- **Fixation distance:** horizontal intersection of both eyes' rays (after re-centre horizontal offsets), updated only
  when both eyes are valid and outside a hold. Clamped to `0.2–4 m`, smoothed as an EMA in diopters (`τ = 0.2 s`,
  default `2 m`). Cannot separate 2 m from 25 m (see [Limits](#limits)).
- **Combined gaze:** each valid eye's ray is intersected with a radius-`D` sphere around the head origin, per-eye
  re-centre offsets are subtracted, and valid eyes are averaged with equal weights (cancelling distance-error parallax).
- **Record write:** fixation point at `D` (`+61`), and per-eye directions from `(±IPD/2, 0, 0)` toward it (using the
  headset IPD saved at calibration), keeping Valve's original vector lengths.
- **One-Euro filter** at publish: cuts fixation RMS jitter by ~30% at ~7–8 ms pursuit lag.

**Blinks and winks:**
- Uses Valve's openness `[10]`. Per-eye `open_min` is calibrated from median openness, alongside an open-only EMA
  baseline `lv` (frozen during holds/closures so blinks don't drag it down).
- **Hold (freezes output):** triggers when either eye drops below `open_min` or dips below `lv`, with reopen hysteresis
  and a short post-reopen settle. Holds for up to **0.5 s** on a real closure (`< open_min`), or **0.1 s** for a
  squint/dip.
- **Early release (gaze moved during the blink):** once both lids pass `open_min` again, the hold ends as soon as the
  live gaze is more than `deg` away from the held one, so foveated streaming does not stay blurred. A low lid pulls the
  measured gaze down (about 7° on reopening, up to ~14°), half as much sideways and never up, so down moves must also
  exceed `lid_deg * mean(usual openness - openness now)`, and sideways moves half of that. A half blink that stays above
  `open_min` follows the same rule. A gaze released before both lids are past the reopen hysteresis is shown but not
  kept, so a closed lid's flicker cannot stick or extend the hard cap. Not at the end of a wink longer than 0.5 s. Conf
  line `early deg lid_deg` (default `4 40`; `180 0` switches it off).
- **Exclusion (winks):** an eye below `open_min` (or not past reopen hysteresis) stays excluded from solving even after
  its 0.5 s hold expires, so during a wink the open eye alone drives the output after 0.5 s.
- **Hard cap:** if both eyes stay closed/excluded, the held gaze is kept for at most **1.0 s** after the last fresh
  gaze (then stops updating; `0.25 s` later publish falls back to Valve's record). A non-fresh, non-held frame disarms
  further holds until a real closure, preventing lifted-headset flicker from re-stamping stale gaze.

## One-eye mode (`tier_one_*` in `tier.h`)

Follows SteamVR's **Track Dominant Eye Only** (`steamvr.eyeTrackingDominantEyeOnly`, `steamvr.dominantEye`). The panel
checks the setting every second, the `--recentre` overlay every 2 s while the panel is closed, and both write
`one_eye R` or `one_eye L` to `active.conf`. Without that line none of this runs.

- **The tracked eye stands in for both:** its network output and snapshot fill both eye slots, so blink holds, fusion and
  re-centring run unchanged and the other eye never affects the gaze.
- **Fixed distance:** `2 m`, since one eye gives no vergence. Near targets keep a small parallax error.
- **No slip detection:** it compares the two eyes. A new wear still gets its 2 s burst.
- **Calibration:** fits only the tracked eye and is saved per eye. Until an eye has its own calibration, its part of the
  two-eye one is used. Re-centre offsets are saved per eye too, and switching the mode starts a new put-on check.

## Calibration (app)

- **21 head-locked dots at 2 m (~35 s, no clicks):**
  - 5 dark dots at `(0°, −2°)` and `(±8°, +4°/−8°)`;
  - 11 grey dots across `±15°` yaw, `+12°` to `−15°` pitch;
  - the 5 dark positions repeated on bright.
  - Dark → grey → bright keeps pupils constricting (fast) instead of dilating (slow), with a short adaptation pause at
    each brightness step, giving contrast for the pupil-diameter term.
- The shim captures reader features + matched network openness at `14.4 Hz` into `/dev/shm/frame-eyecal-cal.bin`.
- **Fit** (`custom_fit.cpp`, sharing `geo_model.h` with the shim):
  1. **Debias:** quadratic `Ei(o)` least-squares fit over valid glint frames after MAD outlier trimming.
  2. **Per-dot medians:** solves optical axis using a centred `±15 s` median debiased `E`; takes per-dot medians of
     axis, pupil diameter, and `ch`.
  3. **Gaze map `C`:** ridge-regularized least squares to each dot's direction from `ch`.
  4. **`Ecal`:** replays the capture through live `gm_frame` to get median head-frame eye positions for re-centring.
  5. **`open_min`:** per-eye blink floor from dot-window openness.
- Saved per lens setting (`custom/bare.json`, `custom/inserts.json`; one-eye calibrations add `-right` or `-left`) with raw features and camera calibration. Bumping
  `kFitVersion` auto-refits stored calibrations on launch without recalibrating (failed refits rename to `.old`).

## Put-on re-centre (`recentre.h`, `recentre.cpp`)

After a new wear, offsets clear and the shim waits ~20 s of settled tracking, then compares `max_e |E_head − Ecal|`:

- **Within 2 mm:** nothing to do.
- **Within 2 mm of the last re-centred wear:** reuses its saved offsets from `custom/recentre` (keyed by calibration id,
  survives restarts).
- **Otherwise:** the `--recentre` overlay prompts via SteamVR's `ShowMessageOverlay` (falling back to its own laser
  overlay if SteamVR's box hangs once), only when no scene app runs. On accept, it hides SteamVR's dashboard
  (`vrcmd --hidedashboard`) and shows a 2 m head-locked dot (yellow → green) with a small dark backing above it so the
  pupil does not constrict.
  - After a short lead-in, the shim waits for `2.5 s` of steady gaze (overlapping `1 s` windows with steady gaze angles
    and steady pupil diameter), sanity-checks offset magnitude and vertical eye agreement, then applies and saves
    (`0644`).
  - Times out after `12 s` without a steady window.
  - While waiting to prompt, settling back within `2 mm` of `Ecal` (or the saved wear's `E`) withdraws the request.

Large fit or depth shifts (`> 2 mm`) leave a per-wear axis offset that one steady centre glance removes.

## Files and IPC

| Path | Writer → reader | Content |
|---|---|---|
| `~/.local/share/frame-eyecal/custom/bare.json`, `inserts.json` (one eye: `-right`, `-left`) | app → app | Stored calibrations, raw capture features, camera cal (for auto-refits) |
| `…/custom/active.conf` | app → shim (polled 1 Hz) | `id`, `geo`, `geoconf`, `euro`, `ipd`, `open_min`, `recentre`, `rcsave`, `one_eye` |
| `…/custom/active-model.conf` | app → shim | Camera model, LEDs, constants, per-eye `B`/`mu` (debias), `C` (map), `Ecal` |
| `…/custom/recentre` (one eye: `-right`, `-left`) | shim → shim (`0644`) | Last re-centre's head-frame `E` and offsets, keyed by calibration id |
| `$XDG_RUNTIME_DIR/frame-eyecal-tracker/` | script → script | Saved `environ`, `cmdline`, `vrserver` PID for swap/restore |
| `/dev/shm/frame-eyecal-shim` | shim → app, overlay | Status, heartbeat, per-frame outcome counters, re-centre state (seqlock) |
| `/dev/shm/frame-eyecal-cal.req`, `-cal.bin` | app ↔ shim | Capture request token and 14.4 Hz feature ring |
| `/dev/shm/frame-eyecal-recentre` | overlay → shim | Dot shown flag and onset time (seqlock) |

## Cost and latency

- **CPU & power (72 fps, VRChat inserts):** ~7% of one core more than Standard (`+5.4%` in tracker, `+1.5%` in service
  + idle overlay; `+0.6%` across all 8 cores). Power `+0.1 W`, below measurement noise.
- **Latency:** tracker-side pursuit lag is ~20 ms vs 80–85 ms for Standard (end-to-end delay in the app's Quick Test is
  ~61 ms, including the display/app pipeline).

## Limits

- **One wearer, one headset:** `kLed` and defaults were fitted on one person. Other faces, eyes, or inserts may fare
  worse.
- **Build-bound:** hook offsets are tied to one `eyetracking` binary. A SteamVR update that replaces it pauses Custom
  until the shim is ported.
- **Distance:** no tracker of this kind separates 2 m from 25 m (~1.85° vergence vs ~1.6° systematic error and ~0.9°
  noise). Distance is steady, not metric beyond ~1 m.
- **First ~7 s after put-on:** physical settling on the face leaves gaze ~0.3° worse.
- **Glint-less stretches:** if lids/lashes hide the reflections, the last valid `E` is held and slips go unnoticed until
  glints return.
- **Fast head shakes while fixating:** gaze swings out (Standard does this too), likely from gaze-vs-head-pose latency
  downstream.
- **Concurrent SteamVR message boxes:** another app opening a box at the same time can leave SteamVR's dialog stuck on
  its default placeholder text; undetectable through OpenVR.

## What was tried and dropped

Historical lab numbers below are mostly from SteamOS 0.4.5 / SteamVR 2.18.2 (the DSP weights, camera buffer, and mmap
layout did not change). Earlier generations replaced by the current design (internally "v3"):

| Generation | What it was | Why it went |
|---|---|---|
| v1 | Valve's output + 11-point quadratic map per eye, lid correction, blink/closed-lid hold, lowered gate for inserts | Sat downstream of Valve's UKF, so its filter lag, drift, and blink edge jumps stayed in the path; bypassing the UKF in v2 beat v1 in every sitting (`1.32 → 1.07°`; `3.41 → 0.96°` after reseat) |
| v2 | Own back-end on raw network output: per-eye gaze + pupil maps, slip EMA, lid correction, own blink hold, 4-dot re-centre | Fixed 2D pupil maps had no 3D eye-position reference, so headset reseats shifted them and the slip EMA could only pull back toward the network's own biased gaze output (`0.7–1.7°` held out across reseats) |
| v2 + geometric anchor | v2 pulled toward the 3D reading | Matched 3D alone while stacking two trackers. Replaced by two-tier (`0.42–0.72°` vs v2 `0.72–1.72°` across held-out wears) |

Ideas tested for the current design and dropped:

| Area | Idea | Result |
|---|---|---|
| Model | 3D reading on every frame / higher reader rate | No settled gain (`0.55` vs `0.56°`), much more CPU; put-on settling is physical so higher rate doesn't shorten it |
| Model | Affine map from network pupil to reader pupil | Fails across reseats (`1.17–1.45°`). Replaced by live 3-read `poff` |
| Model | Pupil-shape correction of the axis | Helped old recordings; held out live was neutral overall and worse on normal wears (`0.46 → 0.81°`) |
| Model | Per-wearer eye constants (`rc`, `kp`, `re`, `nc`) from one calibration | Not identifiable from one wear; worse live (`0.675 → 0.742°`) |
| Model | Range gain, 3×3 linear `E` correction, camera-model tweak | Don't fix per-wear axis error held out; factory camera model ruled out (`<= 0.05°/mm`) |
| Model | Binocular constraints (no vertical vergence / divergence) | Constrain only eye difference, so they cannot shift combined gaze |
| Model | Weighting eyes by pupil-glint position | Equal weights win because they cancel distance parallax |
| Reader | Limbus (iris edge) as a second cue | Found in `15–99%` of frames with `2–7 px` jitter; lids occlude its vertical position |
| Reader | Glint tilt rules; glint-edge bias on pupil fit | Tilt rules gave no gain (minimum spot weight kept instead); glint-edge bias ruled out (`< 0.12°`) |
| Slip / re-centre | Re-centre on every put-on | Hurts normal wears; now triggers only when `E` shifts `> 2 mm` |
| Slip / re-centre | Four re-centre dots, or dots referenced to calibration | No better than one dot (`0.70` vs `0.71°`), more ways to miss a dot |
| Slip / re-centre | Continuous re-centre during wear | Head turns and foam flex shift `E` briefly; put-on only |
| Slip / re-centre | Mahalanobis single-eye slip detector | Missed 3 mm nudges live. Replaced by the two-eye detector |
| Valve stack | Running or retraining Valve's network | Embedded in cDSP firmware (no ONNX model on headset); not feasible |
| Valve stack | Flipping left eye image upright before the network (Valve feeds it upside down) | Two A/B sittings (4 pairs): gains in sitting 1 reversed in sitting 2; dropped |
