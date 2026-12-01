# Axe FX — Architecture

This documents the DSP↔UI contract and the project's hard-won conventions so
future changes (human or agent) don't have to re-derive them. Ground truth:
`src/nam_rig_plugin.h` / `src/nam_rig_plugin.cpp` (DSP),
`resources/neural_amp_modeler_rig.ttl.in` (port map),
`src/nam_rig_ui.mm` + `src/rig_*.mm` (UI).

## Source layout (since the 2026-08 file split)

| File | Role |
|---|---|
| `src/nam_rig_lv2.cpp` | LV2 descriptor: instantiate/run/cleanup, extension data (options, state, worker) |
| `src/nam_rig_plugin.{h,cpp}` | Rig DSP: 3 serial stages (Pedal/Amp/Cab), EQ, tuner, worker model-swap chain |
| `src/wav_ir.{h,cpp}` | Cab-stage `.wav` IR: zero-latency hybrid convolution (direct head + uniform partitioned FFT tail), windowed-sinc resample + transfer-gain correction + truncation fade, smoothed response-based normalization |
| `src/amp_advanced.h` | Pre-amp Bright/Input EQ and the virtual power stage: a negative-feedback loop solved exactly per sample, with Presence/Depth in the feedback path, Sag as supply headroom, Bias plus envelope-driven bias excursion, Master as drive |
| `src/output_transformer.h` | Optional post-power-stage/pre-cab output-transformer profiles: bandwidth, flux-domain core saturation (leaky integrator → saturator → inverse), asymmetry, voicing, high leakage resonance |
| `src/speaker_dynamics.h` | Speaker impedance curve (low resonance + rising voice-coil inductance, both scaled down by Negative Feedback), Thump, excursion compression (lowers the resonance Q), low-band-only Speaker Drive |
| `src/space_fx.h` | `AlignDelay` (cabinet alignment), `StereoDelay` (damped, soft-limited feedback), `PlateReverb` (Dattorro tank + diffused early-reflection cluster for Room) |
| `src/dynamics.h` | Pre-amp dynamics: expander noise gate, one-knob studio compressor, and transient shaper / studio limiter |
| `src/drop_pitch.h` | Pre-amp native-rate polyphonic Drop Pitch / Virtual Capo (-12..+12 st, ports 227, 229–230): 44 ms symmetric zero-phase Sine + 10 ms 4x-COLA dual-scale STFT, coherent-island phase locking, static LTI passive-pickup transfer compensation, and 3-stage sample-deterministic pipeline |
| `src/overdrive.h` | Built-in analog overdrive / boost voices (Mid Drive, Clean Boost, K-Style, Fuzz/Rectified, Tight Metal, etc.) before Pedal NAM |
| `src/pin_eq.h` | 64-pin interactive graphic/custom EQ curve processor (Pre-Amp and Post-Amp Pin EQ slots) |
| `src/oversample.{h,cpp}`, `src/oversample_modes.h`, `src/polyphase_worker.h` | Multi-rate polyphase FIR oversampling (Off, True 2x/4x/8x/16x/32x cascades) and background worker state |
| `src/model_band_limit.h` | Bypassable, configurable Chebyshev Type I low-pass in front of each NAM model that runs above its training rate (ports 228, 231–233) |
| `src/rate_adapter.h` | Rational polyphase sample-rate converter and the 44.1 kHz-family session adapter constants |
| `src/cabinet_worker.{h,cpp}`, `src/ir_normalization.h` | Dual-slot cabinet blending, phase alignment, mic/room modeling, and IR loudness/peak normalization |
| `src/dsp_accel.{h,cpp}`, `src/rig_dsp_cache.h` | SIMD/Accelerate helpers and thread-safe DSP model/IR cache |
| `src/nam_rig_ui.mm` | macOS LV2 & standalone UI: `NAMRigUIController`, AI Copilot drawer (`AICopilot` category), Tone3000 browser tab, header bar, Studio Pro Deck (`addLowerStudioDeck`), LV2 UI descriptor |
| `src/rig_ui_state.h` | `RigUIState` struct: URIDs, LV2 write fn, stage views, UI-side persistence |
| `src/rig_theme.{h,mm}` | Dark palette (`rigBG`…`rigGreen`) + `rigKnobValueText` |
| `src/rig_widgets.{h,mm}` | Shared custom controls: `RigKnob` (arc knob), `RigPanel` (gradient panel), `RigButton`, ImageIO thumbnail decode helpers. Used by BOTH UI targets |
| `src/master_output.h` | Final stereo balance and linked sample-peak limiter; OFF/CENTER bypass all sample processing, including limiter history; zero added latency |
| `src/rig_knobs.{h,cpp}` | `kRigKnobPorts` / `kRigKnobDisplayOrder` (display order = signal chain, not port order) |
| `src/rack_controls.h`, `src/power_tube_controls.h`, `src/transformer_controls.h` | Shared nine-rack order/enable ports, tube-inspired profile parameters, and output-transformer profile definitions |
| `src/rig_control_contract.h`, `src/rig_control_metadata.h` | Auto-generated canonical port/knob/enum schema (`scripts/generate_rig_control_contract.py`) and preset port-to-symbol metadata |
| `src/rig_presets.{h,mm}` | Factory and user rig preset serialization, stage-card presets, and Studio Pro Deck slot presets (`slot-presets.json`) |
| `src/rig_ai_copilot.{h,mm}`, `src/rig_ai_support.{h,mm}`, `src/rig_ai_model_catalog.{h,mm}` | AI Tone Copilot: multi-provider LLM client (Gemini/OpenAI/Anthropic/Ollama/local `agy`/`claude`/`codex`), `jev` candidate ranking, strict JSON parser/clamping, local library catalog scanner, and AI gear-research lookup with its on-disk cache (`~/Library/Application Support/Axe FX/gear-research-cache.json`) |
| `src/rig_riff_recorder.{h,mm}`, `src/rig_riff_renderer.{h,mm}` | Live DI + processed stereo take recorder, spectral/loudness audio telemetry analyzer, and offline A/B candidate renderer |
| `src/rig_local_tone_matcher.{h,mm}`, `src/local_tone_learning.h` | Experimental local target matcher: real-render gear shortlist, locally trained ridge surrogate, verified finalists; no provider calls |
| `src/rig_local_server.{h,mm}`, `scripts/axe_fx_mcp.py` | Local HTTP JSON control server (`127.0.0.1:49162`) and Python stdio MCP bridge for external agent control |
| `src/standalone_main.mm`, `src/standalone_controls.h`, `src/standalone_worker.{h,cpp}` | macOS CoreAudio/CoreMIDI standalone host (`Axe FX.app`), control port binding, LV2 worker queue, and lock-free titlebar stereo output WAV recorder (`~/Music/Axe FX Recordings`) |
| `src/standalone_main_win32.cpp`, `src/nam_rig_win32_ui.cpp`, `src/win32_*.{h,cpp}` | Windows WASAPI standalone host, Win32 UI, preset serialization, and allocation-free control defaults |
| `src/rig_tone_api.{h,mm}`, `src/rig_tone_browser.{h,mm}` | Tone3000 API client (OAuth/PKCE, keychain sessions) and Tone Explorer UI (search pagination, disk cache, downloads, favorites) |

## Experimental local tone matching (macOS standalone)

The Copilot drawer's **Learn & Match** action is separate from **Preview Tone**:
it requires an unclipped paired raw DI take and **Load target sound…** with a target track
(which extracts the isolated guitar stem locally via Demucs by default). The drawer separately shows
**Your guitar**, **Target sound**, and the reason matching is disabled.
The workflow guide shows the next action from current capture, target, matching, and render state.
Target import and ordinary DI recording can happen in either order; Play Along requires the selected
target first. Both inputs precede Learn & Match, then candidate selection precedes Render DI A/B.
Listening before Apply & Save is recommended rather than enforced.
Targets decode through CoreAudio `ExtAudioFile` (WAV/AIFF/MP3/M4A/ALAC/FLAC/CAF) and keep
the whole song in memory (bounded to 32 M samples; longer files are truncated and
flagged). The target row's **Auto / Start / Length (5–20 s)** controls pick the section
(`-[RigRiffRecorder selectReferenceStart:length:automatic:]`); Auto picks the densest
window at 250 ms resolution. `referenceFrames`, `referenceWavData` and `referenceAnalysis`
always describe the selected section, and changing it discards finalists.
`referenceSource` records `demucs`, `stem` or `mix`.
Local matching does not require AI credentials, never sends audio, and never applies/saves
anything automatically. Two explicit, default-off, text-only opt-ins exist:
**Research gear with AI (text only)** (persisted as `local_match_research` in
`ai-config.json`) runs `-[RigAICopilot researchGearForPrompt:completion:]` before
matching when the prompt has no cached research — one provider/CLI call with the
Preview Tone config, SearXNG option and timeouts; Cancel stops it. Cached research is
always used (it ranks the library via `rigAISuggestGearQueries`).
**Search Tone3000 too** downloads up to 3 amps for the top gear queries.
Otherwise only the installed library is consulted.

Cloud audio transport is a separate, default-off provider-setting option:
**Send recordings to cloud AI** attaches both player clips and the target only
on **Preview Tone** and only for supported Gemini/OpenAI API models. It is disabled
with an explanation on Claude or text-only connections. Target import itself
never uploads. Local CLI fallback is enabled automatically in the UI (no checkbox):
an API key takes precedence; otherwise the installed signed-in Claude/Codex/agy
CLI is used with its existing permissions. No CLI is installed or authenticated
automatically, and API defaults retain `sendAudio=NO`.

`rigLocalTonePlan` builds a dry base plus candidate lists: amps (current first, then
catalog amps, one per profile key preferring `rigAIHighestCapacityVariant`; at most 24)
and cab IRs (current cab, catalog cabs, then every WAV under
`<library>/Cab`; at most 400). The base bypasses gate, compressors, space effects,
power/transformer/speaker coloration and Cab B, and neutralizes the linear post-cab
section (Bass/Mid/Treble 0, cuts off, Cab Console pin gains 0, console rack on so cuts
can apply). Input calibration, oversampling and any pedal/OD stay unchanged. The UI
(`matchCopilotLocally:`) builds the catalog with `rigAILibraryCandidatesWithTotalsAndScores`
(limit 60) and keeps more than 4 amps only when the prompt/research ranked any amp
(`maxScores[1] > 0`). With research, `plan.preferOverdrive` is set when its pedals
mention an overdrive/boost, and up to 2 top-ranked installed pedal captures become
`plan.pedals`.

**Why offline cab/EQ screening is exact.** With those bypasses, everything after the
amp model is linear and time-invariant (`processPostChain`): cab IR → cab low/high cut
→ Console pins (both only when a cab was processed and the console rack is on) → DC
blocker → Bass (150 Hz low shelf) / Mid (700 Hz bell) / Treble (3 kHz high shelf),
all RBJ biquads at Q 0.707. Linear filters commute, so an amp rendered once with the
cab off can be convolved with any IR (`WavIR::loadTaps` / `WavIR::loadTapsStereo`: the
engine's exact resampled, 170 ms-tapered, optionally auto-trimmed taps with L/R arrival delay preserved; FFT overlap-add via `DSP::RealFFT`) and re-voiced with
`local_tone_post_eq.h` (`applyPostEq`, mirroring the engine via `pin_eq.h`
coefficients). The real-engine smoke test checks offline vs. engine scores agree.

The matcher freezes inputs on the main thread and does all model loading,
rendering, feature extraction and training on a utility queue. It chooses up to
three non-overlapping, most energetic 1.5-second DI/target excerpts (chronological,
each at least 25% of the loudest window's energy) without normalizing DI; DI excerpts
are joined with 250 ms gaps into one render and measured separately, then averaged.
Feature set v2 (`local_tone_learning.h`, `kFeatureVersion`): 22 1/3-octave band
energies (80 Hz–10 kHz) relative to active-window RMS; crest and dynamic range;
per-region (<400 Hz / 400–2500 Hz / >2500 Hz) band kurtosis and spectral flatness
(fixed 42.7 ms Blackman-Harris frames sampled on a fixed 23.4 Hz grid, so sample
rate does not change the analysis); and median post-onset decay slope. `distance()`
is a weighted RMS (gentle equal-loudness band tilt; texture features down-weighted).
Stereo energy is measured per channel, not downmixed. This is approximate feature distance in dB, **not** a confidence or
perceptual-accuracy percentage; different performances/tunings can bias results.

Search (`local-screen-v1`; at most one quick render per amp when there are more than
4, plus 4 full amp renders + 20 search + 12 verification renders):
0. Quick screen (more than 4 amps): every amp renders one 0.75 s excerpt (+ pre-roll)
   at ≤ True 2x oversampling; each is scored by the best one-shot fit over all cabs.
   The current amp plus the best 3 others continue at full quality.
1. Each remaining amp is rendered once with the cab off; every cab IR is scored offline
   with a one-shot band-model fit of the tone stack and cuts (`solveLinear`), in
   parallel. The top 3 cabs per amp form its shortlist.
2. Every amp-side render is scored by verified offline fits on its shortlist:
   `fitLinear` (band-model solve with measured correction, then damped Gauss-Newton on
   bass/mid/treble and low cut against all features, finite-difference Jacobians from
   real measurements of the EQ'd audio — no engine renders), then `fitMixEq`: six
   gentle Cab Console pins (100 Hz low shelf, 250/600/1500/3500 Hz bells at Q 0.9,
   8 kHz high shelf; ±6 dB) fitted **jointly** with the tone stack and low cut. Pins and
   tone stack overlap, so both are ridged (pins more) toward the smallest adjustment.
   The search objective allows mix EQ, so gear and drive are not bent to imitate the
   target mix's EQ.
3. Nonlinear controls use real amp-only renders: trust-region rounds on amp drive
   (±6/±3/±1.5 dB on the best amp, ±6 on the runner-up), probing then rendering the
   minimum of a quadratic fitted to all comparable renders. The leading amp also tries
   an OD push (and, if it helps, OD was already on, or `preferOverdrive`, a joint
   drive/OD-drive round), the power stage at defaults, and each `plan.pedals` capture
   once (pedals that fail to load are skipped).
4. All cabs are re-screened on the two best renders. The three best distinct
   amp/cab candidates are rebuilt as full presets and **verified by full engine
   renders**; finalists are ranked by those real scores (offline scores are kept as
   `offlineScore`) and undergo measured output-headroom correction. Each finalist's
   joint fit is first polished offline from a neutral tone stack as well (within
   0.02 dB the smaller adjustment wins). It is rendered without mix EQ, and — if the
   offline fit says the pins help by > 0.02 dB — with it; mix EQ is kept only if the
   engine score improves by > 0.01 dB (`RigLocalToneMatch.presetWithoutMixEQ`). The
   drawer's **Mix EQ (Console pins)** toggle switches between the two before A/B or Apply.
Users choose a finalist, run **Render DI A/B** on the full take, and explicitly
**Apply & Save** through the existing acknowledgement/rollback path. Finalists
retain local provenance instead of the currently selected cloud provider.

Run records (version 3: quick and full screening, every evaluation's controls/pedal/
cab/score, delta_controls, finalists with fitted EQ, mix-EQ pins and offline/engine scores,
target features; no raw audio) are saved as per-run JSON under
`~/Library/Application Support/Axe FX/Local Tone Training/`.

### Prior Training Reuse & Render Cache (Phase D)
- **LocalToneMemory**: Prunes training records to a 500-file maximum (LRU by modification date).
  Parses past training records by normalized amp profile key (`amp_key`), extracting empirical
  gradient and curvature priors for gain-staging controls. When $\ge 2$ past training runs exist
  for an amp, the trust-region optimizer regularizes Round 1 toward the prior gradient and shrinks
  the design to 1 probe per dimension instead of 2, accelerating convergence.
- **Local Derived Render Cache**: Stored under `~/Library/Caches/Axe FX/LocalMatch/` (bounded to
  500 MB max with a 400 MB prune target via LRU eviction). Pre-cab amp renders are keyed by a
  SHA-256 digest of input DI frames, amp capture path, drive controls (`amp_drive`, OD push,
  power stage), sample rate, and oversampling mode. Repeated runs on the same DI take instantly
  retrieve cached renders across screening and search phases.

### Demucs-Aware Scoring & Symmetric Re-Scoring (Phase D)
- **Separation Quality**: Reference import and finalist re-extraction share `rigDemucsArguments`:
  `htdemucs_6s`, four shifted predictions, 50% chunk overlap, and float32 WAV output.
  This trades longer processing for reduced artifacts; the experimental guitar model can still
  discard guitar content. Stereo is preserved, and no corrective EQ is applied to the reference.
- **Band De-weighting**: When `referenceSource == @"demucs"` (e.g. guitar isolated via local Demucs),
  frequencies below 100 Hz (bass/kick bleed) and above 8000 Hz (source separation smear and phase
  cancelation) are de-weighted at $0.3\times$ in the feature distance calculation.
- **Stem Summation**: Non-guitar Demucs stems (`drums.wav`, `bass.wav`, `vocals.wav`, `other.wav`, etc.)
  are decoded and summed into `referenceBackingFrames` on `RigRiffRecorder` when importing a Demucs target.
- **Accurate Demucs Re-score (Opt-in)**: Checkbox `"Accurate Demucs re-score (slow)"` in the AI Copilot
  drawer mixes verified finalist renders with the backing stems and re-runs local Demucs guitar
  extraction offline before scoring, ensuring finalists and target share identical separation artifacts.

### Play-Along Recording & DTW Note-by-Note Alignment (Phase E)
- **Play-Along Recording**: Added `copilotPlayAlongBtn` ("● Play Along") in `NAMRigUIController` and `startPlayAlong` / `stopPlayAlong` in `RigRiffRecorder`. When recording, the loaded target sound section is played back through monitors/headphones via an isolated `AVAudioPlayer` (`_playAlongPlayer`) while simultaneously capturing the user's guitar DI without stopping the target playback or mixing it into DI.
- **Dynamic Time Warping (DTW) Aligner (`src/local_tone_align.h`)**: Header-only, dependency-free audio onset and spectral alignment:
  - Onset envelope computed via spectral flux on half-wave rectified STFT magnitudes with a 10 ms hop.
  - Normalized cross-correlation across onset envelopes extracts coarse time lag.
  - Sakoe-Chiba banded DTW maps candidate frames to target frames within a constrained window around the coarse offset lag.
  - Voiced-frame spectral distance: computes octave-band spectral level differences across aligned frames.
  - Scoring blend: when normalized cross-correlation peak $\ge 0.5$, score is blended as $0.5 \cdot \text{stat} + 0.5 \cdot \text{aligned}$. Otherwise, falls back to statistics-only score.

### CLAP Audio Embedding Re-Ranking (Phase E)
- **CLAP Embedding Script (`scripts/tone_embed.py`)**: CLI taking `--target <path>`, `--candidates <path1> ...`, with `--mock` option and optional LAION-CLAP integration, returning cosine embedding distances in JSON.
- **Opt-in Embedding Re-ranking**: Behind the `"Embedding re-rank (CLAP)"` checkbox in the AI Copilot drawer (`copilotEmbeddingRerankButton`). When active, verified finalist renders are scored with `tone_embed.py`, blending cosine embedding distance: $\text{score} = \text{score} + 0.5 \cdot d_{\text{embed}}$.

### Unified "Match Tone" Flow (Phase E)
- **Unified Pipeline**: Learn & Match integrates prompt research (optional) $\to$ amp screening $\to$ cab IR screening $\to$ gain-staging optimization $\to$ analytic tone stack & mix EQ fit $\to$ verified full-engine renders $\to$ DTW alignment $\to$ optional Demucs re-score $\to$ optional CLAP embedding re-rank $\to$ ranked finalists.
- Candidate popups and gear log display DTW confidence, aligned distances, and embedding distances alongside tone stack and mix EQ pins.
Cancellation is cooperative between renders; an individual render or opted-in
online search must finish. Closing the drawer/rig cancels or discards the work.
No heavy work is added to the audio callback and no LV2 ports are added.

Verification: `python3 tests/test_local_tone_matcher.py`; real-engine smoke via
`cmake --build build --target verify_local_match_engine -j8`, then
`build/src/verify_local_match_engine <temporary-training-dir> <amp.nam> [cab-ir-folder]` (asserts offline and engine scores agree and the hidden cab wins).

## Port map (rig plugin) — APPEND-ONLY, never renumber

| Index | Symbol | Dir | Meaning |
|---|---|---|---|
| 0 | `control` | in | Atom sequence (patch messages) |
| 1 | `notify` | out | Atom sequence (DSP→UI patch:Set) |
| 2/3 | `input`/`output` | audio | |
| 4 | `input_level` | in | dB |
| 5 | `output_level` | in | dB |
| 6 | `quality_scale` | in | fixed 1.0 (knob removed) |
| 7/8/9 | `pedal_enabled`/`amp_enabled`/`cab_enabled` | in | toggles |
| 10 | `auto_cab` | in | toggle (always on) |
| 11 | `cab_auto_bypassed` | out | 1 when amp is a full-rig model |
| 12/13/14 | `bass`/`mid`/`treble` | in | dB |
| 15 | `gate_threshold` | in | dB, −80 = OFF |
| 22 | `amp_drive` | in | dB between pedal and amp |
| 23 | `gate_release` | in | expander release, ms |
| 24 | `ir_normalization` | in | Peak (1) / Loudness (2, default). Both normalize the sample-rate-corrected IR without changing its tone. Removed Preserve (0) and Original (3) values recall as Loudness; mode changes glide without reloading the IR. |
| 25 | `cab_level` | in | post-cab dB trim |
| 26 | `cab_low_cut` | in | Hz, 0 = OFF |
| 27 | `cab_high_cut` | in | Hz, 20 kHz = OFF |
| 28 | `compressor` | in | one-knob amount, 0–100% |
| 16 | `tuner_enable` | in | toggle |
| 17 | `tuner_note` | out | MIDI note, −1 = none |
| 18 | `tuner_cents` | out | ±50 |
| 29 | `latency` | out | frames, `lv2:latency` for host PDC (graded True cascade delay: 2x=59, 4x=67, 8x=70, 16x=71, 32x=71 per group; 0 at base rate) |
| 30 | `transformer_type` | in | Amp output-transformer profile (0..12): Captured/Off, Modern, US Vintage, UK Vintage, Small Iron, Tight Metal, Extended Range, Thrash Bite, Doom Iron, Studio Linear, Tweed Bloom, Class-A Chime, Bass Iron |
| 31 | `output_r` | audio out | Right channel of the cabinet mix |
| 32 | `stereo_width` | in | 0–100%; equal-power pan spread between Cab A (left) and Cab B (right). Each cabinet keeps its own stereo image at every setting; 0 = both cabinets summed to the same dual-mono blend Spatial OFF uses |
| 33 | `room` | in | 0–100%; diffused, damped early reflections from the plate reverb's input stage, 0 = off |
| 34–41 | `presence`/`depth`/`sag`/`bias`/`negative_feedback`/`bright`/`input_eq`/`master` | in | Optional advanced amp shaping; all neutral by default and independent of ports 12–14 post EQ |
| 42–46 | `speaker_profile`/`speaker_drive`/`speaker_compression`/`speaker_thump`/`speaker_resonance` | in | Optional amp-to-cab speaker-load interaction. Captured/Off is exact bypass; Auto matches whole tokens of the Cab A file name and falls back to Cab B's name when Cab A is absent or matches no family (see port 235 `speaker_profile_b` for independent Cab B selection). |
| 47 | `cab2_enabled` | in | toggle; Cab B runs parallel to Cab A from the same post-amp tap (default off) |
| 48 | `cab2_level` | in | dB trim on Cab B |
| 49 | `cab2_delay` | in | -10 to +10 ms alignment; negative delays Cab A, positive delays Cab B, 0 adds no user delay (default 0) |
| 50–53 | `delay_time`/`delay_feedback`/`delay_damping`/`delay_mix` | in | Stereo delay after the cabinets; mix 0 = exact bypass |
| 54–58 | `reverb_mix`/`reverb_decay`/`reverb_size`/`reverb_damping`/`reverb_predelay` | in | Plate reverb after the delay; mix 0 = exact bypass (Room stays independent) |
| 59 | `cab2_polarity` | in | toggled/integer; 0 = normal, 1 = inverted Cab B polarity (default 0) |
| 60–70 | `transformer_low_cut`/`transformer_high_cut`/`transformer_drive`/`transformer_mix`/`transformer_flux`/`transformer_voice_freq`/`transformer_voice_gain`/`transformer_voice_q`/`transformer_leakage_freq`/`transformer_leakage_gain`/`transformer_leakage_q` | in | Iron core model trims: frequency/drive/Q ratios default 1, gain offsets default 0 dB, mix offset defaults to 0 percentage points |
| 71-78 | `delay_enabled`/`reverb_enabled`/`spatial_enabled`/`power_enabled`/`sculpt_enabled`/`transformer_enabled`/`speaker_enabled`/`cab_console_enabled` | in | Per-rack toggled/integer enables, all default 1; connections optional |
| 79 | `power_tube_enabled` | in | Independent Tube Character rack enable, default 1; connection optional |
| 80 | `power_tube_type` | in | Captured (0), 6L6-inspired (1), EL34-inspired (2); default Captured; connection optional |
| 81 | `power_tube_character` | in | 0-100% character, default 50%; 0 is neutral; connection optional |
| 82 | `mid_push` | in | 0-100%; Pre-Amp Tonal Sculpt midrange bell before the amp capture (750 Hz, Q 0.8, up to +9 dB), runs in the amp's True domain after Bright/Input EQ; 0 = exact bypass; connection optional |
| 83–178 | `{sculpt,transformer,cab_console,speaker}_pin{1..6}_{shape,freq,gain,q}` | in | Graph pin EQ (`src/pin_eq.h`): 4 panes × 6 bands × 4 params. Shape 0 Off / 1 Bell / 2 Low Shelf / 3 High Shelf; 20 Hz–20 kHz; ±18 dB; Q 0.1–10. No pin or 0 dB = exact bypass; connection optional |
| 179 | `od_drive` | in | 0-100%; Pre-Amp Tonal Sculpt TS-style overdrive (`src/overdrive.h`), first in Sculpt ahead of Amp Drive, in the amp's True domain; 0 = exact bypass; connection optional |
| 180 | `od_tone` | in | 0-100%, default 50%; overdrive treble roll-off (1st-order, 700 Hz–8.4 kHz); only while Drive > 0 |
| 181 | `od_level` | in | -12..+12 dB, default 0; overdrive output trim; only while Drive > 0 |
| 182–184 | `compressor_attack`/`compressor_release`/`compressor_enabled` | in | Pre-amp compressor timing and independent bypass |
| 185 | `od_enabled` | in | Pre-amp boost bypass |
| 186–189 | `post_compressor`/`post_compressor_attack`/`post_compressor_release`/`post_compressor_enabled` | in | Post-FX Studio stereo compressor: amount 0–100%, attack 1–100 ms (default 8), release 10–1000 ms (default 120), independent enable (default 1); all optional |
| 190 | `od_tight` | in | Pre-amp overdrive tight high-pass cutoff (100–1500 Hz, default 720 Hz); sweeps pre-clip low-cut bandpass corner |
| 191 | `od_voicing` | in | Pre-amp overdrive diode voicing: 0=Classic TS (symmetric silicon), 1=SD-1 (asymmetric silicon, rich 2nd harmonic), 2=LED Turbo (high headroom red LEDs), 3=Germanium (vintage warm early compression), 4=Clean / No Diodes (linear boost without diode clipping or self-bias; Drive, Tight, Tone and Level remain active); default 0 |

| 195 | `output_ceiling` | in | -24..0 dB; default 0 = OFF/exact bypass, negative values enable final stereo-linked sample-peak limiting after FX and reference tone; instantaneous attack, 80 ms release, no makeup gain or lookahead |
| 196 | `output_balance` | in | -100..100%; default 0 = CENTER/exact bypass; attenuate right for negative values, left for positive; 5 ms smoothing away from center |
| 197 | `output_reduction` | out | Limiter gain reduction in dB, with meter decay; zero while bypassed; excluded from presets |
| 198 | `tone_eq_mode` | in | Tone & Voicing post-stack EQ: 0 = original Bass/Mid/Treble (default), 1 = seven-band graphic EQ; stores the last edited audio source; view switching does not change it; optional |
| 199–226 | `tone_eq_pin{1..7}_{shape,freq,gain,q}` | in | Independent stereo tone EQ at the original post-stack position; fixed bell bands at 40, 80, 240, 750, 2200, 6600, 12000 Hz, ±18 dB; shape/frequency/Q ports fixed for compatibility; optional |
| 227 | `drop_pitch` | in | -12..12 semitones; default 0 = exact bypass; pre-amp Drop Pitch / Virtual Capo (`src/drop_pitch.h`); integer; optional |
| 228 | `model_band_limit` | in | 0 = off (default), 1 = on; A/B switch for the 20.5 kHz low-pass in front of each NAM model that runs above its training rate (`src/model_band_limit.h`), 5 ms fade; rig-wide, not stored in or recalled by presets, never set by the AI Copilot; optional |
| 229–230 | `drop_pitch_attack`/`drop_pitch_sustain` | in | Drop Pitch shaper knobs in `Input & Gate`: Attack `0–100%` (default `50%`, pick snap & onset detector), Sustain `0–100%` (default `50%`, tracking hold & decay recovery); smoothed live, persisted in presets, excluded from AI Copilot; optional |
| 231–233 | `model_band_limit_cutoff`/`model_band_limit_slope`/`model_band_limit_ripple` | in | Configurable HF Filter parameters in `Input & Gate`: Cutoff `4000–24000 Hz` (default `20500 Hz`), Slope `0..3` (`12/24/36/48 dB/oct`, default `3`), Ripple `0.01–1.00 dB` (default `0.05 dB`); bypassed bit-identically when `model_band_limit` (228) is `0`; excluded from AI Copilot; optional |
| 234 | `spatial_center_blend` | in | Centered Stereo Blend toggle (`0` = full-width Dome stereo, `1` = center blend); optional |
| 235 | `speaker_profile_b` | in | Cab B Speaker Load Profile (`0..7` explicit profiles or `8` = `Match Cab A` default). When matched (`8`), Cab B tracks `speaker_profile` (with independent `Auto` filename detection when `speaker_profile = 1`). |
| 236–237 | `cab_low_cut_slope`/`cab_high_cut_slope` | in | Master Cab Low/High Cut filter slopes (`0 = 12 dB/oct` default, `1 = 18 dB/oct`, `2 = 24 dB/oct`); optional |
| 238 | `cab_ir_auto_trim` | in | Auto-trim shared leading digital silence from loaded WAV cab IRs while keeping L/R relative arrival delay (`0` = off default, `1` = on); triggers async worker reload when toggled; optional |

The Tone & Voicing selector switches between linked knob and lever views without
writing audio controls. Edits project the complete EQ response into the other
view with a bounded least-squares fit (`src/tone_eq_link.h`). The last edited
control set remains the audio source, so toggling views never changes the tone
or discards seven-band detail. The three knobs approximate a seven-band curve.
Preset restore batches both sets of values, then updates the derived view once;
legacy presets with only Bass/Mid/Treble populate the levers on recall. Repeated
host echoes do not trigger reciprocal writes. Cab Console pins remain independent.


Neutral output utilities skip sample writes entirely, including peaks above full scale.
Returning to OFF/CENTER clears their histories immediately. Existing output trim placement,
FX behavior and reported latency are unchanged; older presets initialize both new controls to zero.

Path parameters: `…#rig-{pedal,amp,cab,cab2}-model` (Stage 0..3). `.nam` cabinets
use the amp oversampling mode (`amp_oversample`, port 21). When Cab B uses an
independent `speaker_profile_b` (port 235) or runs solo
(`cab_enabled = 0, cab2_enabled = 1`), its speaker dynamics and Speaker Pin EQ
execute per-sample in the amp's True domain (or in `processPostChain` when no
active True cascade covers them) before entering the Cab B chain. WAV cabinet
IRs load via `WavIR::loadStereo` (folding >2 multichannel files down deterministically
to stereo and optionally applying `cab_ir_auto_trim` before resampling).

The pedalboard adds Pedal 2 and Pedal 3 at stage indices 4 and 5, with path
parameters `…#rig-pedal2-model` and `…#rig-pedal3-model`. Ports 192/193
independently enable them (default off); port 194 stores the six permutations
of slots 1/2/3: 123, 132, 213, 231, 312, 321. All pedals share the existing
pedal oversampling control (port 20). Reordering uses the model-switch fade,
then resets converter histories at the silent commit. Extra inactive slots are
omitted from the serial chain; the original single-pedal path retains its
existing grouping, gain, filtering and latency. Rig presets append the two
stages while retaining the original first four stage indices.

New ports go AFTER the highest existing index. Saved Element sessions restore
by index — renumbering breaks them.

Rack enables are additive controls: existing parameter ports and values stay
unchanged. Rig presets capture all nine enables and recall every enable port;
missing legacy values always restore 1 rather than preserving a stale OFF.
The standalone host connects a separate rack-control array and bounds transformer
writes to ports 60..70, independently of the total plugin port count. UI metadata
requests host notifications for all nine enable symbols. These are host-owned
control ports; custom LV2 State save/restore remains limited to model paths.
Each sound rack has an ON/OFF header button that preserves its parameter values.
Rack switching uses the existing 5 ms fade-out/latch/fade-in, including wet audio;
requests wait for an in-progress model transition rather than interrupting its tails.
Spatial OFF preserves cabinet stereo and uses per-channel equal-power dual-cab
mixing without Width or Room. Console OFF skips trims, cuts, polarity and user
alignment, but retains cabinet processing and mandatory converter compensation.
Power OFF also disconnects its Presence/Depth and speaker-feedback damping.
Plate and Room have independent wet bypasses and history resets; their existing
shared Size/Damping/Predelay shaping remains available to the enabled branch.

Polarity is saved/captured/applied with presets, including A/B snapshots; a
missing legacy value always applies 0. Reset to Default restores 0, while
cabinet quick presets preserve the user's polarity selection. The UI requests
host notifications for both alignment and polarity.

Transformer trims preserve existing factory sounds and saved sessions. The four
spec cards open editors showing absolute Hz/dB/Q/drive/mix values derived from
the selected model and its trims; the DSP and UI share the profile definitions.
Selecting a factory model in the UI or Reset Model Tweaks restores neutral trims;
host profile automation preserves trims. Rig presets, A/B snapshots, and the
transformer slot preset menu capture all 11 trims. Missing legacy values restore
neutral trims. Captured / Off remains exact bypass and disables the editors.
Live trims glide over approximately 20 ms at the amp's processing-domain rate,
on a persistent 32-sample cadence, without resetting filter or core histories.

## Input gate

`NoiseGate` (`src/dynamics.h`) runs before Input Level and the compressor,
without lookahead or added latency. Threshold -80 dB is exact bypass and resets
gate history. Opening uses a 0.15 ms envelope attack, 0.08 ms of above-threshold
onset confirmation across short AC troughs (rejecting isolated spikes), and a
0.1 ms gain attack. Rejected spikes cannot raise the closed expansion envelope.
Independent tail tracking retains 6 dB hysteresis, a 20 ms hold, and the existing
2:1 expansion curve with a -60 dB gain floor. Natural tails ease into expansion
with up to twice the selected gain-release time. A large fast/slow envelope
divergence against a fixed 25 ms reference below the close threshold, confirmed
for 3 ms, latches mute behavior: 3 ms detector decay,
at most 5 ms remaining hold, and the selected gain-release time. A confirmed
onset clears that latch immediately. Controls and preset port indices do not
change; signals below the opening threshold still cannot reliably reopen the gate.

## Post-FX compressor

`StereoCompressor` (`src/dynamics.h`) runs at session rate after the cabinet mix,
post EQ and output trim, before stereo delay and plate/room reverb. It uses the
louder channel's envelope and one shared gain for both channels, preserving the
stereo image. Amount uses the pre-amp compressor's 6 dB soft-knee curve: threshold
−12 to −36 dB, ratio 1:1 to 6:1. Makeup is the static reduction of a −12 dBFS
peak (`compressorMakeupDb`, 0 to +20 dB), so a signal that peaks there keeps
its level at every Amount. It adds no lookahead or latency.
Both compressors share `CompressorCore`: the sidechain passes a 100 Hz
one-pole high-pass, the level is the peak of the last
10 ms (flat across the cycles of a low note, no detector release), and the
gain reduction is smoothed once, in dB, so Attack and Release are its time
constants at every signal level (release starts after the 10 ms window).
Amount and wet bypass glide over ~10 ms; settled OFF or Amount 0 is bit-exact.
Bypass leaves all controls and delay/reverb tails intact. The existing nine-rack
contiguous port array is unchanged; the new independent enable lives at 189.
Rig presets, A/B snapshots and the `post_compressor` slot dropdown capture all
four controls. Older presets restore neutral Amount 0, 8/120 ms and enable 1.

## Sculpt overdrive

`Overdrive` (`src/overdrive.h`) models the TS9 gain stage: the clean input
passes at unity and only the op-amp feedback branch clips,
`y = tone(x + clip(g · bp(x))) · level`. `bp` is the 720 Hz high-pass
(4.7k/47n) plus the feedback-cap low-pass (51p across 51k + Drive);
`g = (51k + Drive)/4.7k` with an audio-taper 500k pot; `clip` is a soft
symmetric algebraic limit at 0.25 FS. At domain rates of 352.8 kHz and above
the clipper output is the mean of the diode curve between consecutive inputs
(first-order antiderivative antialiasing, `clipIntegral`; the LED and
Germanium integrals come from a Hermite table plus a series). Below that rate
the two-sample mean is an audible treble loss, so the clipper stays
instantaneous. It runs first in Sculpt, before Amp
Drive, Input EQ, Bright, Mid Push and the Sculpt pins, so those shape the
pedal's output into the capture. Engaging/disengaging crossfades over ~10 ms
and Drive 0 is bit-exact. The Sculpt graph adds the linear post-clip Tone and
Level (`Overdrive::postClipResponseDb`); the level-dependent clipping is not
drawn. Sculpt slot presets saved before the overdrive existed recall it OFF.

## Graph pin EQ

The Sculpt, Transformer, Speaker and Cab Console graphs share one frequency axis
(log 20 Hz–20 kHz, ±18 dB) and each hosts an `NAMPinEQEditor` overlay:
double-click adds or removes a pin, drag sets frequency/gain, scroll sets Q,
right-click picks bell/shelf. Each pane is six RBJ bands (`PinEq`, double
precision) on appended ports 83–178. Sculpt pins run pre-amp after Mid Push,
Transformer pins after the output transformer and Speaker pins after the
speaker load, all in the amp's True domain;
Cab Console pins run on the stereo cab mix after the cuts, at session rate. The
owning rack's ON/OFF bypasses its pins. Gain/frequency/Q glide ~20 ms; a shape
change glides to 0 dB, switches at unity and glides back. Rig presets and A/B
snapshots capture all 96 values; the four slot presets capture their pane's 24.
Presets and slot presets saved before pins existed recall with no pins. The
graphs draw the DSP's actual filter magnitudes (Sculpt, cuts, the speaker
load's quiet-signal response) on the same axes.

## "Oversampling" reality — and TRUE oversampling (2x, optional)

**NeuralAudio's built-in "oversampling" is dilation scaling**, not resampling.
It multiplies WaveNet dilations by `hostRate/modelRate` at LOAD time. There
is no resampler. Consequences:

- Only `architecture == "WaveNet"` models (and the WaveNet submodels of an A2
  `SlimmableContainer`) are rate-adapted by dilation scaling. An **LSTM** has
  no dilations, but the loader runs it as F native-rate phase copies whenever
  the domain rate is an integer multiple F of the model rate (see the
  polyphase paragraph below), so it joins the True domain like a WaveNet. The
  rig runs every other architecture, and an LSTM whose phase split failed, at
  its native rate: `work()` records
  the model's own rate (`LV2SwitchModelMsg::nativeRate`) and `process()` wraps
  the stage in DOWN(session/native) → model → UP on the stage's own converter
  bank (`Plugin::runNativeDomain`). The converters emit a count that jitters
  around the block size on odd block sizes, so a small output queue turns the
  pass into an exact, block-size-independent delay (119 frames at 2:1, 181 at
  4:1, 273 at 8:1) that is added to `lv2:latency`; the first frames after a
  converter reset are silence. Mode NONE keeps the unadapted reference
  behaviour. A native-rate AMP model cannot join a True domain, so with a
  True mode selected its analog-modelled stages get their own: UP → overdrive,
  Amp Drive, Sculpt → DOWN in front of the model and UP → power stage,
  transformer, speaker → DOWN behind it (`analogUp` / `analogDown`, two
  cascade latencies added to `lv2:latency`).
- Only works when `hostRate % modelRate == 0`. `modelRate` defaults to 48000
  if absent. Sessions at 44.1 / 88.2 / 176.4 kHz do not divide 48 kHz, so the
  rig runs at 48 / 96 / 192 kHz internally instead (`Plugin::sampleRate`) and
  converts at its edges (`Plugin::hostSampleRate`, `src/rate_adapter.h`):
  `Plugin::process()` resamples the input 160/147, calls `processCore()` on
  private buffers, and resamples both outputs 147/160. The converters are
  polyphase Kaiser sinc filters (flat to 20 kHz, 100 dB stopband). The path is
  an exact 70-frame delay at every block size, added to `lv2:latency` together
  with the internal latency scaled to session frames. The final balance and
  ceiling (`MasterOutput`) then run on the session-rate output, so the ceiling
  stays a hard sample limit. Other rates that do not divide the model rate
  still run the model at the wrong rate.
- Changing host rate requires reloading every model
  (`loader.SetExternalSampleRate()` must precede `CreateFromFile()`).
- Even when it engages, the model's nonlinearity still fires once per
  host-rate sample — aliasing from the distortion is reduced, not eliminated.

**How the dilation-scaled model is executed (polyphase, `PolyphaseModel.h`).**
With every dilation scaled by F, each conv tap only reads samples of the same
phase (t mod F) and everything else is per-sample, so the scaled WaveNet is
exactly F independent native-rate copies, copy p running on samples p, p+F, ...
The loader (`SetPolyphaseOversampling`, default on) builds it that way: F
native-rate models in a `PolyphaseModel` that deinterleaves each block, runs
the copies, and reinterleaves. Same output as dilation scaling to float
rounding (≥120 dB below signal), but each copy gets the fast static/A2 kernels
instead of falling back to NAM Core / the dynamic WaveNet (scaled dilations
never match the static architectures). It applies to plain WaveNets
(no `condition_dsp`, no post-stack head conv wider than 1); other WaveNets
keep dilation scaling. It also applies to every LSTM: F copies on the F
sample phases are the recurrent network with each unit delay stretched to F
samples, which is the only way to run an LSTM above its native rate. A True
mode therefore oversamples an LSTM amp instead of leaving it at 48 kHz
(alias noise of the 16-unit fixture at a 96 kHz session: -53 dB to -91 dB). 8-channel layers (A2) also have an ARM NEON kernel
(`Neon8.h`), bit-identical to the scalar path. A2 at True 8x / 96k session:
681 → 308 ms of CPU per second of audio in `nam_bench`; full rig 894 → 453
µs per 128-frame block. Verified by `tests/verify_polyphase_model.cpp`
(build target `verify_polyphase_model`; pass extra `.nam` paths to test them).

The standalone `PolyphaseWorker` admits short native-phase blocks by grouped
work rather than a fixed 32-sample cutoff: 16–31 samples per phase require
at least 64 samples in each thread's phase range; fewer than 16 stay serial.
The existing policy for ≥32 samples is unchanged. Helpers remain synchronous,
deadline-gated, allocation-free and bounded to three. Rejected jobs alone fall
back to the caller; successfully published recurrent DSP is never retried.

`src/rig_dsp_cache.h` caches unchanged dB gains, rate-derived glide/envelope
coefficients, compressor timing and equal-power Width gains. The callback's
rounding mode is part of each key; model calibration is keyed by its current
recommended dB values, not pointer identity. Cab B alone owns its stage's gain
caches while dispatched. Moving controls retain the original per-sample math
and smoothing cadence; settled Width uses the same gain pair for the whole
slice. Neither optimization adds latency or changes quality/oversampling.

**Per-stage oversampling (ports 20/21)** uses the six-mode dropdown
None / True 2x / True 4x / True 8x / True 16x / True 32x (port values 0, 4, 5, 6, 7, 8). Fresh instances default both
nonlinear stages to **True 8x** for maximum sound quality; lower modes remain
available for live CPU/latency trade-offs. Legacy port 19 remains only for
saved-session compatibility and is ignored by DSP:

- **Mode 0 — Off**: models load with external rate pinned to 48000, so
  NeuralAudio's dilation is a no-op. A/B reference only — a 48k model in
  a 96k session sounds detuned, which is exactly what a non-rate-adapted
  model does with no compensation.
- **Mode 1 — Legacy**: models load at the session rate — the
  long-standing dilation behavior, unchanged from before this feature.
- **Mode 2 — True 2x..32x**: the pedal + amp stages (and `.nam` cab models)
  run inside a genuine oversampled domain — UP(Nx) → model → DOWN(1x)
  via a graded multi-rate polyphase FIR cascade in `src/oversample.{h,cpp}`:

- Graded cascade (`setCascadeLevel(0..4)`): Level 0 (`1x <-> 2x`) uses a
  119-tap dual-branch Kaiser low-pass (`fc = 21.7/96.0`, β = 8.85, exact
  linear phase and unity DC gain on both branches, ~89 dB stopband right at
  base Nyquist and >99 dB above 28 kHz), eliminating `18–24 kHz` converter
  imaging into high-gain stages and `24–30 kHz` alias foldback; Levels 1..4
  use progressively shorter Kaiser half-bands (`31 / 23 / 19 / 15` taps,
  `>89..94 dB` rejection across their wide transition bands). Standalone
  default-constructed `Up2x`/`Down2x` retain the 47-tap Kaiser half-band
  reference (`tests/test_oversample_2x.py`).
- Models are re-created at `2*sampleRate` external rate (worker thread) when
  the mode switches to True 2x — dilation scaling then matches the 2x
  domain, so a 48k model in a 96k session runs 4x-dilated inside the
  oversampled region.
- The cab IR and the 3-band EQ are LINEAR and stay at base rate (linear
  stages cannot alias). Measured: **21 dB less alias clutter** through a
  hard-clipper than base-rate processing (tests/verify_oversample_cpp.cpp).
- The DSP→UI input meter (`#rig-input-db`) is unrelated to this toggle.
- Spec + validation: `tests/test_oversample_2x.py` (Python reference) and
  `tests/verify_oversample_cpp.cpp` (C++ harness, run by run_all.sh).

Adjacent enabled NAM stages using the same True factor share one oversampled
domain (`UP -> pedal -> amp -> optional .nam cab -> DOWN`). This avoids
redundant converter filtering and lets ultrasonic products from an upstream
nonlinear stage participate in the next model's response. Mixed factors and
WAV cab IRs form domain boundaries.

Related DSP-chain guarantees:

- Amp block order inside the domain: model → per-stage 5 Hz DC blocker →
  virtual power stage (`AmpAdvanced::processPostAmp`) → output transformer →
  speaker impedance/dynamics. Every model stage gets its own in-domain DC
  blocker so NAM DC offsets never reach the sag envelope, the bias point, the
  flux integrator, or the excursion detector.

- The power stage is a feedback loop `y = L·[sat(u/L + b) − sat(b)]`,
  `u = A·(x − β·F(y))`, solved exactly per sample (linear below the knee,
  quadratic above). Presence/Depth are shelves in F; their closed-loop effect
  is `(1+Aβ)/(1+Aβ·g)`, so the shelf gain is derived from the requested dB and
  the current loop gain. Negative Feedback sets β (0.15 … 0.90); it also
  scales the speaker impedance curve (damping). Sag lowers the ceiling L and
  shifts the bias; Master scales the input drive with `1/sqrt(drive)` makeup.

- Power Tube Character appends enable/type/amount at ports 79/80/81. Captured
  (type 0), Tube OFF, and settled Character 0% preserve the legacy power-stage
  calculation. 6L6-inspired and EL34-inspired profiles interpolate clipping
  knee, headroom, asymmetry and bias sensitivity inside the same feedback
  solver, not a second serial saturator. These are design voicings, not measured
  tube replacements: a NAM amp capture already contains its original tubes.
  Power and Tube bypass independently; Tube ON works with Power OFF using
  neutral supply/feedback controls. Speaker damping still belongs to Power.
  Family changes latch through the existing fade; editing a bypassed family
  does not reset the active Power envelope. Amount glides over 15 ms.

- The transformer's `Captured / Off` and the speaker's `Captured / Off` are
  bit-transparent. The transformer has no low resonance and no envelope of its
  own any more: the low resonance belongs to the speaker block and the supply
  behaviour to the power stage.

- Control smoothing & EQ precision: AmpAdvanced, the post EQ, the pin EQs,
  and the cab cuts glide their settings in 32-sample chunks and recompute
  coefficients only when a smoothed value changes; the neutral state snaps
  exactly so bit-transparency is kept. `DcBlocker`, `Biquad`, and
  matched-response EQ/pass filters (`pinCoefficients`, `pinPassStages` in
  `src/pin_eq.h`, shared with `src/local_tone_post_eq.h`) compute and iterate
  in `double` precision to preserve Nyquist accuracy and low-frequency stability.

- Cabinets: a stereo WAV IR loads both channels (`WavIR::load(..., channel)`);
  the IR limit is 170 ms (`WavIR::kMaxSeconds`). Cab B takes the same post-amp
  tap as Cab A, then alignment/polarity, level, and equal-power spread by Width.
  `.nam` cabinets (single Cab A and parallel Cab A / Cab B) follow
  `amp_oversample` (port 21) via `desiredStageMode`. When single Cab A uses the
  same True oversampling factor as the upstream amp/pedal group, it stays in
  that shared True cascade; in parallel Cab A + Cab B mode (or mixed oversampling
  factors), Cab A runs via `processTrueCab` (`osUp[2]`/`osDown[2]`) or its
  native domain in `processPostChain`, while Cab B runs concurrently on
  `CabinetWorker` via `processCabB` (`osUp[3]`/`osDown[3]`). A native-rate or
  True-oversampled `.nam` cabinet reports its extra oversampling/conversion
  latency through `parallelCabExtras`, which reports `max(extraA, extraB)` on
  `lv2:latency` and delays the shorter branch via `cabAlign`/`cab2Align` to
  match. Signed user alignment additionally delays A for negative values or B
  for positive values (up to 10 ms), with no added user delay at 0. Master Low
  Cut and High Cut support selectable `12 / 18 / 24 dB/oct` Butterworth slopes
  (`cab_low_cut_slope` / `cab_high_cut_slope`, ports 236–237). With both
  cabinets active, a 200 Hz low shelf of −20·log10(cos θ + sin θ) dB, scaled by
  the A/B level balance, removes the coherent low-frequency build-up of the
  equal-power blend (−3 dB at Width 0, 0 dB hard-panned, 0 dB when either cab is
  muted or Cab B is polarity-inverted). All post-chain processing (cabs, trims,
  EQ, fade, effects) runs in maxBufferSize slices on internal stereo buffers;
  the two output ports may alias.

- Effects run after the transition fade so model swaps never cut delay or
  reverb tails.

- Each graded True cascade delays by a fixed, block-size-independent amount
  (2x = 59, 4x = 67, 8x = 70, 16x = 71, 32x = 71 base frames); the sum over
  active groups is reported on port 29 (`lv2:latency`) every block for host PDC.
- A ~5 Hz DC blocker runs after the stages whenever a model processed the
  block (NAM models emit DC; the converters pass DC at unity). Model-free
  chains skip it and stay bit-transparent.
- Stage enable toggles are LATCHED through the 5 ms equal-power fade (same
  path as model swaps) — they apply at the fade's zero crossing, never
  mid-waveform.
- `process()` slices the stage chain into `maxBufferSize` blocks, so a host
  that exceeds (or never negotiated) `maxBlockLength` cannot overrun
  NeuralAudio's fixed model buffers.

## DSP→UI messaging

- **Continuous/host-polled values** (e.g. `cab_auto_bypassed`, tuner ports):
  plain output control ports; UI reads them in `portEvent` (format 0).
- **Human-rate UI updates** (tuner note/cents): `patch:Set` objects forged into
  the `notify` port from `process()`, keyed by URIs
  `…#rig-tuner-note` / `…#rig-tuner-cents` (defined in BOTH
  `nam_rig_plugin.h` and mirrored as `#define`s in `nam_rig_ui.mm` — the UI
  target must NOT include the DSP header, it drags NeuralAudio in).
  Sends are CHANGE-GATED (only on note change / ≥1¢ drift) so the notify
  stream never floods.
- **Tuner tools** (`rig_tuner_workspace.mm`, `tuner_tools.h`): the tuner page
  provides string targets and custom tuning presets, a 10-second pitch history,
  stable-note intonation capture, and A4 calibration (400–480 Hz). Preferences
  and user tunings persist in the `AxeFXTunerTools` defaults dictionary.
  The detector supports 30–1400 Hz. Separate `patch:Set` float telemetry at
  roughly 30 ms intervals carries raw MIDI pitch, confidence and signal level;
  the existing settled note/cents ports retain their acquisition behavior.
  Shared transient property URIs live in `tuner_protocol.h`.
  Reference-tone frequency/gain commands use atom properties, without new
  control ports. The oscillator follows guitar muting/effects, uses a 10 ms
  amplitude ramp, and requires renewal within 750 ms. Leaving the tuner or
  bypassing it stops playback; intonation capture is disabled during playback.
- **UI→DSP**: `patch:Set` with `atom:Path` on properties
  `…#rig-{pedal,amp,cab}-model`, scheduled onto the worker thread.

## Worker model-swap chain (the only correct pattern here)

UI sends path → `work()` loads the model OFF the audio thread →
`workResponse()` (audio thread) swaps pointers and schedules a deferred
`kWorkTypeFree` for the OLD model → worker deletes it later. Never load or
free on the audio thread; never touch `rig->models[]` from `work()`.

Both standalone hosts compose `StandaloneWorker` rather than maintaining
separate worker implementations. Its stable schedule feature is connected
before plugin initialization; processing starts afterward. Audio callbacks
still use `try_lock` to take one response snapshot, unlock, then deliver it.
Stop audio callbacks and external scheduling before `stop()`: it drains queued
work and delivers remaining responses while the worker is still available for
deferred frees, then joins before the plugin is destroyed. WASAPI shutdown
requires a confirmed thread join, not an unchecked three-second timeout.

## UI-side persistence (Element-specific)

LV2 State `save/restore` is host-driven and does NOT run on a plain app
switch that recreates the plugin instance, and the DSP worker chain never
fires for loads in Element. So the UI is the single source of truth:
`RigUIState::sendPath()` writes path + thumbnail URL + toneId to
`~/Library/Application Support/Axe FX/rig-model-paths.txt`, and
`restoreSelectedPaths()` re-sends at the end of `instantiate()`. Do not add
DSP-side persistence hooks — they are dead code in this host.

## "Oversampling" reality

NeuralAudio's oversampling multiplies WaveNet dilations by
`hostRate/modelRate` at LOAD time. There is no resampler. Consequences:

- Only `architecture == "WaveNet"` models (and the WaveNet submodels of an A2
  `SlimmableContainer`) are rate-adapted by dilation scaling. An **LSTM** has
  no dilations, but the loader runs it as F native-rate phase copies whenever
  the domain rate is an integer multiple F of the model rate (see the
  polyphase paragraph below), so it joins the True domain like a WaveNet. The
  rig runs every other architecture, and an LSTM whose phase split failed, at
  its native rate: `work()` records
  the model's own rate (`LV2SwitchModelMsg::nativeRate`) and `process()` wraps
  the stage in DOWN(session/native) → model → UP on the stage's own converter
  bank (`Plugin::runNativeDomain`). The converters emit a count that jitters
  around the block size on odd block sizes, so a small output queue turns the
  pass into an exact, block-size-independent delay (119 frames at 2:1, 181 at
  4:1, 273 at 8:1) that is added to `lv2:latency`; the first frames after a
  converter reset are silence. Mode NONE keeps the unadapted reference
  behaviour. A native-rate AMP model cannot join a True domain, so with a
  True mode selected its analog-modelled stages get their own: UP → overdrive,
  Amp Drive, Sculpt → DOWN in front of the model and UP → power stage,
  transformer, speaker → DOWN behind it (`analogUp` / `analogDown`, two
  cascade latencies added to `lv2:latency`).
- Only works when `hostRate % modelRate == 0`. `modelRate` defaults to 48000
  if absent. Sessions at 44.1 / 88.2 / 176.4 kHz do not divide 48 kHz, so the
  rig runs at 48 / 96 / 192 kHz internally instead (`Plugin::sampleRate`) and
  converts at its edges (`Plugin::hostSampleRate`, `src/rate_adapter.h`):
  `Plugin::process()` resamples the input 160/147, calls `processCore()` on
  private buffers, and resamples both outputs 147/160. The converters are
  polyphase Kaiser sinc filters (flat to 20 kHz, 100 dB stopband). The path is
  an exact 70-frame delay at every block size, added to `lv2:latency` together
  with the internal latency scaled to session frames. The final balance and
  ceiling (`MasterOutput`) then run on the session-rate output, so the ceiling
  stays a hard sample limit. Other rates that do not divide the model rate
  still run the model at the wrong rate.
- Changing host rate requires reloading every model
  (`loader.SetExternalSampleRate()` must precede `CreateFromFile()`).

## Tone3000 integration rules

- Search pagination is **cache-first and lazy** (disk cache,
  `~/Library/Application Support/Axe FX/SearchCache`,
  SHA1(request path).json, 10-min TTL; page 1 per search, more on scroll).
  Eager full pagination trips the rate limit (100 req/min) and gets the
  machine WAF-403-blocked.
- OAuth login is **manual-only**: the browser opens from exactly ONE place —
  the Connect button. Background paths (instantiate, timers, 401 handlers)
  are silent-only; on failure show an inline "Not connected" state.
- Search results keep their OWN array in server order; favorites/local items
  append AFTER — never interleaved.

## Studio Pro Deck — Slot Preset Dropdown Rule

- Every rack slot across all Studio Pro Deck panes (Post-FX Studio, Power Stage & Iron, Cab Lab & Speaker, and any future pane or slot created) MUST use `addSlotPresetDropdown(...)` (`src/nam_rig_ui.mm`) instead of a row of inline preset chip buttons.
- Each slot's dropdown menu lists the built-in factory presets for that module followed by any user-saved presets (persisted to `~/Library/Application Support/Axe FX/slot-presets.json`), plus `Save Preset`, `Save Preset As…`, `Rename Preset…`, and `Delete Preset` commands.
- Every sound-processing rack, including Power Tube Character, must have an
  independent ON/OFF header button. OFF bypasses its processing without
  rewriting parameters; controls remain editable, and presets capture bypass.

## Build & install

`./build.sh` = cmake configure → build both LV2 plugins and Axe FX standalone simultaneously →
install bundle to `~/Library/Audio/Plug-Ins/LV2/neural_amp_modeler.lv2/` → codesign →
dlopen smoke check → install standalone to `/Applications/Axe FX.app` (signed with persistent
local keychain identity for macOS microphone permissions) → relaunch running audio apps.
Build intermediates live OUTSIDE the repo. A rebuilt `.so` does nothing until the DAW
re-instantiates the plugin (reload Element).
