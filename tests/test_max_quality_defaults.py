#!/usr/bin/env python3
"""Guard the rig's fresh-instance maximum-quality policy.

Best-sound builds must start both nonlinear stages in genuine True 8x,
keep A2/Slimmable models on their full tier, and expose the same selection
in both master and per-stage UI controls.
"""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
ttl = (ROOT / "resources/neural_amp_modeler_rig.ttl.in").read_text()
header = (ROOT / "src/nam_rig_plugin.h").read_text()
ui = (ROOT / "src/nam_rig_ui.mm").read_text()
dsp = (ROOT / "src/nam_rig_plugin.cpp").read_text()
standalone = (ROOT / "src/standalone_main.mm").read_text()
cmake = (ROOT / "src/CMakeLists.txt").read_text()


def port_default(index: int) -> float:
    match = re.search(
        rf"lv2:index\s+{index}\s*;(?:(?!lv2:index).)*?lv2:default\s+([-0-9.]+)",
        ttl,
        re.S,
    )
    assert match, f"missing default for port {index}"
    return float(match.group(1))


assert port_default(20) == 6.0, "fresh pedal stage must default to True 8x"
assert port_default(21) == 6.0, "fresh amp stage must default to True 8x"
assert "osApplied = {kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8}" in header, (
    "all neural stages (pedal/amp/cab A/cab B) must start in True 8x"
)
assert "osRequested = {kOsTrue8, kOsTrue8}" in header
assert 'addItemsWithTitles:@[@"None", @"True 2x", @"True 4x", @"True 8x", @"True 16x", @"True 32x"]' in ui
assert "osPopup" not in ui
assert "[so selectItemAtIndex:3]" in ui
assert "loader.SetDefaultQualityScaleFactor(1.0f)" in dsp
assert "response.model->SetQualityScaleFactor(1.0f)" in dsp
assert 'option(NAM_WORKSTATION_PARALLEL_MODELS_DEFAULT "Enable macOS parallel model phases by default" ON)' in cmake
assert 'option(NAM_WORKSTATION_PARALLEL_CABS_DEFAULT "Enable macOS threaded NAM cabinets by default" OFF)' in cmake
assert 'parallelModels ? std::strcmp(parallelModels, "0") != 0' in standalone
assert ': NAM_WORKSTATION_PARALLEL_MODELS_DEFAULT != 0;' in standalone
assert ': NAM_WORKSTATION_PARALLEL_CABS_DEFAULT != 0;' in standalone
print("  PASS  fresh rig defaults to full-tier True 8x on every nonlinear stage")
print("  PASS  macOS standalone defaults to parallel models with a serial opt-out")
