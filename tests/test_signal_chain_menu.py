#!/usr/bin/env python3
"""Verify the standalone Signal Chain dropdown menu wiring and exact DSP ordering."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
standalone = (ROOT / "src/standalone_main.mm").read_text()
ui_mm = (ROOT / "src/nam_rig_ui.mm").read_text()

# 1. Menu wiring in StandaloneAppDelegate
for sym in (
    "_appSignalChainSubmenu",
    'initWithTitle:@"Signal Chain"',
    "populateSignalChainMenu:",
    "selectSignalChainNode:",
    "copySignalChainAction:",
    "signalChainSnapshot()",
    "navigateToSignalChainTargetInActiveRig",
    "copyActiveRigStagePaths",
):
    assert sym in standalone, f"standalone_main.mm missing {sym}"

assert "void copyActiveRigStagePaths(" in ui_mm, "nam_rig_ui.mm missing copyActiveRigStagePaths"
assert "void navigateToSignalChainTargetInActiveRig(" in ui_mm, (
    "nam_rig_ui.mm missing navigateToSignalChainTargetInActiveRig"
)

# 2. Verify menu item is placed right after Headphone Monitoring Mode in _appMenu
hp_pos = standalone.index('[appMenu addItem:hpMenuItem];')
chain_pos = standalone.index('[appMenu addItem:chainMenuItem];')
assert hp_pos < chain_pos, "Signal Chain submenu must appear after Headphone Monitoring Mode"

# 3. Verify exact DSP execution order in buildSignalChainNodes
fn_start = standalone.index("buildSignalChainNodes(")
fn_end = standalone.index("formatSignalChainFlowText(", fn_start)
body = standalone[fn_start:fn_end]

ordered_stages = [
    '@"Audio Input Source"',
    '@"Raw Input Meter & Tuner"',
    '@"Noise Gate"',
    '@"Input Level Trim"',
    '@"Drop Pitch / Virtual Capo"',
    '@"Palm-Mute Pocket Tightener"',
    '@"Pre-Amp Compressor"',
    '@"Pedal %zu NAM"',
    '@"Pre-Amp Overdrive / Boost"',
    '@"Amp Drive"',
    '@"Pre-Amp Tonal Sculpt (Pre-Amp EQ)"',
    '@"Pre-Amp Level Meter"',
    '@"Amp HF Filter (Model Band-Limit)"',
    '@"Amp NAM"',
    '@"Dynamic Power Stage & Tube"',
    '@"Output Transformer"',
    '@"Speaker Dynamics"',
    '@"Post-Amp Level Meter"',
    '@"Cab A (Inline .nam)"',
    '@"Parallel Cabinets (Cab A + Cab B)"',
    '@"Spatial Acoustics & Stereo Width"',
    '@"Cab Console (Cuts & Pin EQ)"',
    '@"Post-Chain DC Blocker"',
    '@"Post-Amp Tone EQ"',
    '@"Output Level Trim"',
    '@"Post-FX Stereo Compressor"',
    '@"Stereo Delay"',
    '@"Room & Plate Reverb"',
    '@"Tuner Tone & Metronome Mix"',
    '@"Master Output Limiter & Balance"',
    '@"Standalone Safety Guard & Recording Tap"',
    '@"Headphone Monitoring Mode → Out"',
]

cursor = 0
for label in ordered_stages:
    idx = body.find(label, cursor)
    assert idx != -1, f"Missing or out-of-order signal chain stage: {label}"
    cursor = idx + len(label)

print("  PASS  Signal Chain dropdown wiring, clipboard flow, and exact DSP ordering verified")
