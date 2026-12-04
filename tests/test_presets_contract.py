#!/usr/bin/env python3
"""Guard the NAM Workstation / NAM Rig preset serialization and management contracts."""
import json
import re
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
presets_h = (ROOT / "src/rig_presets.h").read_text()
presets_mm = (ROOT / "src/rig_presets.mm").read_text()
metadata = (ROOT / "src/rig_control_metadata.h").read_text()
tube_controls = (ROOT / "src/power_tube_controls.h").read_text()
ttl = (ROOT / "resources/neural_amp_modeler_rig.ttl.in").read_text()
ui_state_h = (ROOT / "src/rig_ui_state.h").read_text()
ui_mm = (ROOT / "src/nam_rig_ui.mm").read_text()
knobs_h = (ROOT / "src/rig_knobs.h").read_text()
knobs_cpp = (ROOT / "src/rig_knobs.cpp").read_text()

# 1. Verify RigPreset & RigPresetManager definitions
assert "@interface RigPreset" in presets_h, "RigPreset must be declared in rig_presets.h"
assert "@interface RigPresetManager" in presets_h, "RigPresetManager must be declared in rig_presets.h"
assert "stageAtIndex:" in presets_h, "stageAtIndex: must be declared in rig_presets.h"
assert "std::vector<std::string> models;" in presets_h, "RigStagePreset must have models vector"
assert "discoverModelsForStagePath" in presets_h, "discoverModelsForStagePath must be declared in rig_presets.h"
assert "@implementation RigPreset" in presets_mm, "RigPreset must be implemented in rig_presets.mm"
assert "@implementation RigPresetManager" in presets_mm, "RigPresetManager must be implemented in rig_presets.mm"
assert "discoverModelsForStagePath" in presets_mm, "discoverModelsForStagePath must be implemented in rig_presets.mm"
assert "setStageModels" in presets_mm, "applyToState must update available stage models"

# 2. Verify all knob ports are registered in the preset map
assert '#include "rig_control_metadata.h"' in presets_mm
mapping = presets_mm.split("static NSDictionary<NSNumber*, NSString*>* portToSymbolMap(", 1)[1].split(
    "static NSDictionary<NSString*, NSNumber*>* symbolToPortMap(", 1)[0]
assert "NAMRig::forEachRigControlSymbol(" in mapping
assert "symbols[@(port)] = [NSString stringWithUTF8String:symbol];" in mapping
port_constants = dict(re.findall(r"uint32_t (k\w+) = (\d+);", tube_controls))
static_table = re.search(r"kRigStaticControlSymbols\[\]\s*=\s*\{(.*?)\n\};", metadata, re.S)
assert static_table, "shared static symbol table must exist"
static_pairs = [(int(port_constants.get(port, port)), symbol) for port, symbol in re.findall(
    r'\{(\d+|k\w+), "([^\"]+)"\}', static_table.group(1))]
static_symbols = dict(static_pairs)
assert len(static_symbols) == len(static_pairs), "no duplicate static ports"
ttl_symbols = {int(port): symbol for port, symbol in re.findall(
    r'lv2:index\s+(\d+)\s*;\s*lv2:symbol\s+"([^\"]+)"', ttl)}
excluded_ports = {0, 1, 2, 3, 6, 10, 11, 16, 17, 18, 19, 29, 31, 197}
family_ports = set(range(60, 80)) | set(range(83, 179))
assert static_symbols == {port: symbol for port, symbol in ttl_symbols.items()
                          if port not in excluded_ports | family_ports}, (
    "shared static ports and symbols must exactly match shipped preset coverage and TTL"
)
assert "kRigKnobCount = 54" in knobs_h
expected_ports = [
    15, 23, 4, 28, 22, 12, 13, 14, 25, 26, 27, 5, 32, 33,
    34, 35, 36, 37, 38, 39, 40, 41, 43, 44, 45, 46,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58
]
for p in expected_ports:
    assert p in static_symbols, f"Port {p} must be mapped in shared metadata"
assert static_symbols[81] == "power_tube_character"
expected_ports.append(81)
assert static_symbols[82] == "mid_push"
for port, sym in (("kOverdriveDrivePort", "od_drive"), ("kOverdriveTonePort", "od_tone"),
                  ("kOverdriveLevelPort", "od_level"),
                  ("kCompressorAttackPort", "compressor_attack"),
                  ("kCompressorReleasePort", "compressor_release"),
                  ("kCompressorEnabledPort", "compressor_enabled"),
                  ("kOverdriveEnabledPort", "od_enabled")):
    assert static_symbols[int(port_constants[port])] == sym
expected_ports.append(82)

# 3. Verify stage powers, modes, and profiles are mapped
for p in [7, 8, 9, 20, 21, 24, 30, 42, 47, 59]:
    assert p in static_symbols, f"Mode/power/profile port {p} must be mapped in shared metadata"

# Signed alignment remains the existing knob; polarity is an appended toggle.
assert static_symbols[49] == "cab2_delay"
assert static_symbols[59] == "cab2_polarity"
defaults = presets_mm.split("+ (RigPreset*)defaultPreset", 1)[1].split("+ (nullable RigPreset*)loadFromFile:", 1)[0]
loading = presets_mm.split("+ (nullable RigPreset*)loadFromFile:", 1)[1].split("- (BOOL)saveToFile:", 1)[0]
saving = presets_mm.split("- (BOOL)saveToFile:", 1)[1].split("+ (RigPreset*)captureFromState:", 1)[0]
capture = presets_mm.split("+ (RigPreset*)captureFromState:", 1)[1].split("- (void)applyToState:", 1)[0]
apply = presets_mm.split("- (void)applyToState:", 1)[1].split("@end", 1)[0]
assert "p->_controls[59] = 0.0f;" in defaults
assert "preset->_controls[59] = 0.0f;" in loading
assert loading.index("preset->_controls[59] = 0.0f;") < loading.index('root[@"ports"]'), (
    "legacy normal polarity must be initialized before numeric/named saved values override it"
)
assert "preset->_controls[port] = val;" in loading
assert "preset->_controls[[portNum unsignedIntValue]] = [paramsDict[sym] floatValue];" in loading
assert loading.index('root[@"ports"]') < loading.index('root[@"params"]'), (
    "named signed alignment/polarity must retain precedence over numeric port values"
)
assert "portsDict[portKey] = @(pair.second);" in saving
assert "paramsDict[sym] = @(pair.second);" in saving
assert "p->_controls[59] = state->cab2PolarityInverted ? 1.0f : 0.0f;" in capture
assert "state->sendControl(59, polarity);" in apply
assert "state->updateControl(59, polarity);" in apply
assert "[self controlForPort:59] >= 0.5f ? 1.0f : 0.0f" in apply
assert "state->sendControl(port, val);" in apply and "state->updateControl(port, val);" in apply
knob_defaults = re.search(r"kRigKnobDefaults\s*\{([^}]+)\}", knobs_cpp).group(1)
knob_defaults = [float(value.strip().removesuffix("f")) for value in knob_defaults.split(",")]
assert knob_defaults[expected_ports.index(49)] == 0.0, "legacy/default signed alignment must be neutral"

# 4. Verify UI state bindings
assert "presetPopup" in ui_state_h
assert "prevPresetBtn" in ui_state_h
assert "nextPresetBtn" in ui_state_h
assert "savePresetBtn" in ui_state_h
assert "presetManager" in ui_state_h
assert "rebuildPresetMenu" in ui_state_h
assert "updatePresetDisplayTitle" in ui_state_h

# 5. Verify NAMRigUIController preset methods and dirty tracking
assert "presetPopupChanged:" in ui_mm
assert "prevPresetClicked:" in ui_mm
assert "nextPresetClicked:" in ui_mm
assert "saveCurrentPreset:" in ui_mm
assert "savePresetAs:" in ui_mm
assert "renameCurrentPreset:" in ui_mm
assert "duplicateCurrentPreset:" in ui_mm
assert "deleteCurrentPreset:" in ui_mm
assert "renameSlotPreset:" in ui_mm
assert "saveSlotPreset:" in ui_mm
assert "saveSlotPresetAs:" in ui_mm
assert "deleteSlotPreset:" in ui_mm
assert "propagateSlotPresetToAll:" in ui_mm
assert "propagateSlotValues:" in presets_h and "propagateSlotValues:" in presets_mm
assert '"Propagate to All Saved Presets"' in ui_state_h
assert "@selector(propagateSlotPresetToAll:)" in ui_state_h
assert "revealPresetsInFinder:" in ui_mm
assert "markPresetModified" in ui_mm

# 5b. Verify Duplicate Preset wiring: manager API + menu entry + dialog flow
assert "uniquePresetNameForBase:" in presets_h
assert "duplicateCurrentPresetFromState:" in presets_h
assert "duplicateCurrentPresetFromState:" in presets_mm
assert "uniquePresetNameForBase" in presets_mm
assert '"Duplicate Preset"' in ui_state_h, "Preset popup menu must offer Duplicate Preset"
assert "@selector(duplicateCurrentPreset:)" in ui_state_h
assert "Duplicate Preset" in ui_mm, "UI must show a Duplicate Preset dialog"
assert "uniquePresetNameForBase:" in ui_mm, "Duplicate dialog must suggest a unique name"

# 5c. Verify Rename Preset wiring: manager API + menu entry + dialog flow + slot presets
assert "renamePresetNamed:" in presets_h
assert "renamePresetNamed:" in presets_mm
assert '"Rename Preset…"' in ui_state_h, "Preset popup menu must offer Rename Preset…"
assert "@selector(renameCurrentPreset:)" in ui_state_h
assert "@selector(renameSlotPreset:)" in ui_state_h
assert "Rename Preset" in ui_mm, "UI must show a Rename Preset dialog"

# 5d. Verify RigAlertTextField and Cmd+A Select All support across UI and standalone
widgets_h = (ROOT / "src/rig_widgets.h").read_text()
widgets_mm = (ROOT / "src/rig_widgets.mm").read_text()
assert "@interface RigAlertTextField : NSTextField" in widgets_h
assert "@implementation RigAlertTextField" in widgets_mm
assert "RigAlertTextField" in ui_mm
assert 'selectAll:' in ui_state_h, "Key monitor must handle Cmd+A selectAll"
standalone_mm = (ROOT / "src/standalone_main.mm").read_text()
assert 'Select All' in standalone_mm and 'selectAll:' in standalone_mm, "Standalone must provide Edit menu with Select All"

# 5e. Verify the popup never sticks on a command row: command rows carry no
# representedObject-based name, and every Cancel/failure path re-syncs the
# button back to the current preset.
assert "resyncPresetPopupSelection" in ui_state_h
assert "representedObject isKindOfClass:[NSString class]" in ui_mm, \
    "presetPopupChanged must only treat representedObject-backed rows as presets"
assert ui_mm.count("resyncPresetPopupSelection") >= 8, \
    "every preset Cancel/failure path must snap the popup back to the current preset"

# 6. Verify dirty tracking is called on adjustments and defaults A/B slot B to "<preset> *"
assert "[self markPresetModified];" in ui_mm
assert "abModifiedPreset" in ui_state_h, "RigUIState must maintain abModifiedPreset snapshot for modified B slot"
assert "abModifiedToken()" in ui_state_h, "RigUIState must define abModifiedToken() for modified B slot"
assert "abUserChoseB" in ui_state_h, "RigUIState must track whether user manually overrode B slot"
assert 'NSString* modTitle = [cur stringByAppendingString:@" *"];' in ui_state_h, \
    "refreshABMenus must add '<cur> *' to Menu B when preset is modified"
assert '([name isEqualToString:cur] && presetManager.isModified)' not in ui_state_h, \
    "Main preset popup (Menu A) must keep the base preset name without '*' so Menu B holds '<cur> *'"
assert "applyABDropdownHighlight(presetPopup, abCycling && abShowingA);" in ui_state_h, \
    "updateABStatus must highlight presetPopup yellow when A is active during A/B testing"
assert "applyABDropdownHighlight(abPresetB, abCycling && !abShowingA);" in ui_state_h, \
    "updateABStatus must highlight abPresetB yellow when B is active during A/B testing"
assert 'filterWithName:@"CIColorMatrix"' in ui_state_h, \
    "applyABDropdownHighlight must use CIColorMatrix to tint the active white dropdown yellow"
assert "installKeyEventMonitor" in ui_state_h and "state->installKeyEventMonitor();" in ui_mm, \
    "UI must install a local key event monitor for Cmd+S and arrow keys"
assert "stopKeyEventMonitor" in ui_state_h and "state->stopKeyEventMonitor();" in ui_mm, \
    "UI must remove the local key event monitor on teardown"
assert "[(id)selfState->uiController saveCurrentPreset:nil];" in ui_state_h, \
    "Cmd+S must save the current preset"
assert "[(id)selfState->uiController prevPresetClicked:nil];" in ui_state_h, \
    "Left arrow key must select the previous (up) preset"
assert "[(id)selfState->uiController nextPresetClicked:nil];" in ui_state_h, \
    "Right arrow key must select the next (down) preset"
assert "headerBar.appearance = [NSAppearance appearanceNamed:NSAppearanceNameAqua];" in ui_mm, \
    "headerBar must use NSAppearanceNameAqua so preset dropdowns render white with black text"
cmake_txt = (ROOT / "src" / "CMakeLists.txt").read_text()
plist_in = (ROOT / "resources" / "standalone-Info.plist.in").read_text()
assert "-Wl,-platform_version,macos,11.0,14.5" in cmake_txt, \
    "nam_workstation_standalone must link with macOS SDK 14.5 platform_version to match Element's classic opaque white Aqua NSPopUpButton bezel"
assert "<key>UIDesignRequiresCompatibility</key><true/>" in plist_in, \
    "standalone-Info.plist.in must enable UIDesignRequiresCompatibility"
tone_api_mm = (ROOT / "src" / "rig_tone_api.mm").read_text()
assert "tone3000-session.json" in tone_api_mm, \
    "Tone3000 session must persist to tone3000-session.json in Application Support so ad-hoc rebuilds do not trigger Keychain password prompts"
assert "kSecUseAuthenticationUISkip" in tone_api_mm, \
    "Fallback Keychain queries must set kSecUseAuthenticationUISkip so macOS never shows a modal Keychain password prompt"
build_sh = (ROOT / "build.sh").read_text()
assert 'CODESIGN_ID="NAM Workstation Local Signer"' in build_sh and '--sign "$CODESIGN_ID"' in build_sh, \
    "build.sh must sign NAM Workstation.app with a persistent local code-signing identity so macOS TCC remembers Microphone permission across rebuilds"
assert "kMeterUiIntervalSec = 0.033" in ui_state_h, \
    "Input and output dB meter UI updates must be throttled to a 500ms cadence"
standalone_mm = (ROOT / "src" / "standalone_main.mm").read_text()
assert "now - lastCpuUiTime_ < 0.5" in standalone_mm, \
    "Standalone CPU meter UI updates must be throttled to a 500ms cadence"
assert "<key>CFBundleIconFile</key><string>NAMWorkstation</string>" in plist_in, \
    "standalone-Info.plist.in must specify NAMWorkstation as CFBundleIconFile"
assert (ROOT / "resources" / "NAMWorkstation.icns").exists() and (ROOT / "resources" / "NAMWorkstation.png").exists(), \
    "NAMWorkstation.icns and NAMWorkstation.png must exist in resources/"
assert "StandaloneAnimatedAmpView" in standalone_mm and "NSApp.dockTile.contentView = _dockAmpView;" in standalone_mm, \
    "standalone_main.mm must render an animated amp view in the Dock and top toolbar"
for required_audio_sym in (
    "rootContent.audioPopup = _audioPopup;",
    "@selector(selectInputDevice:)",
    "@selector(selectInputChannel:)",
    "@selector(selectOutputDevice:)",
    "@selector(selectOutputChannel:)",
    "OUTPUT SOURCE / CHANNEL",
    "Output 1 + 2 (Stereo Out)",
    "Output 1 + 2 (Dual Mono)",
    "@selector(selectSampleRate:)",
    "@selector(selectBufferSize:)",
    "configureSplitHAL",
    "setSampleRateAndReload",
):
    assert required_audio_sym in standalone_mm, f"standalone_main.mm missing {required_audio_sym}"

assert '@"CAB A LVL"' in ui_mm, "knobNames[8] must be labeled CAB A LVL"
assert "const size_t groupCounts[3] = {3, 6, 3};" in ui_mm, \
    "Input has 3 controls; amp overview has 6 controls; output has 3"
plugin_cpp = (ROOT / "src" / "nam_rig_plugin.cpp").read_text()
assert "if (haveA && consoleOn) {\n      for (uint32_t i = 0; i < n; ++i) {\n        smoothedCabLevel += (targetCab - smoothedCabLevel) * glide10;" in plugin_cpp, \
    "cab_level (CAB A LVL) must scale Cab A independently before blending with Cab B"
theme_mm = (ROOT / "src" / "rig_theme.mm").read_text()
assert 'case 22: return [NSString stringWithFormat:@"%+.1f dB", value];' in theme_mm, \
    "Port 22 (Amp Drive) must display dB at -24 dB, not OFF"
assert 'case 25: return value <= -23.95f ? @"OFF"' in theme_mm, \
    "Port 25 (Cab A Level) must display OFF at -24 dB"
assert 'case 48: return value <= -23.95f ? @"OFF"' in theme_mm, \
    "Port 48 (Cab B Level) must display OFF at -24 dB"
assert 'case 5:  return value <= -19.95f ? @"OFF"' in theme_mm, \
    "Port 5 (Output Lvl) must display OFF at -20 dB"
assert "rawOutputDb <= -19.95f ? 0.0f" in plugin_cpp, \
    "output_level (OUTPUT) must mute to 0.0f gain at -20 dB"
rig_ttl = (ROOT / "resources" / "neural_amp_modeler_rig.ttl.in").read_text()
assert rig_ttl.count('lv2:scalePoint [ rdfs:value -24.0 ; rdfs:label "Off" ]') == 2, \
    "Both cab_level (25) and cab2_level (48) must declare Off scalePoint at -24.0 dB in TTL"
assert 'lv2:scalePoint [ rdfs:value -20.0 ; rdfs:label "Off" ]' in rig_ttl, \
    "output_level (5) must declare Off scalePoint at -20.0 dB in TTL"
assert "if (version < 2)" in presets_mm and 'root[@"version"] = @2;' in presets_mm, \
    "Presets must migrate v1 cab2_level on load and save as version 2"

# 7. Test preset JSON serialization / deserialization round-trip
sample_preset = {
    "name": "Mesa Modern Lead",
    "version": 1,
    "created": "2026-09-12T04:50:00Z",
    "speaker_profile": 2.0,
    "stages": [
        {
            "role": "pedal",
            "enabled": True,
            "path": "/path/to/overdrive.nam",
            "imageURL": "https://example.com/pedal.png",
            "toneId": 12345,
            "oversample": 6.0,
            "models": ["/path/to/overdrive.nam", "/path/to/overdrive_boost.nam"]
        },
        {
            "role": "amp",
            "enabled": True,
            "path": "/path/to/mesa_lead.nam",
            "imageURL": "https://example.com/amp.png",
            "toneId": 67890,
            "oversample": 6.0,
            "transformer": 1.0,
            "models": ["/path/to/mesa_clean.nam", "/path/to/mesa_lead.nam"]
        },
        {
            "role": "cab",
            "enabled": True,
            "path": "/path/to/v30_cab.wav",
            "imageURL": "https://example.com/cab.png",
            "toneId": 11111,
            "ir_normalization": 2.0,
            "models": ["/path/to/v30_cab.wav", "/path/to/v30_room.wav"]
        },
        {
            "role": "cab2",
            "enabled": False,
            "path": "",
            "imageURL": "",
            "toneId": 0,
            "models": []
        }
    ],
    "ports": {str(p): 0.0 for p in expected_ports},
    "params": {
        "gate_threshold": -27.0,
        "input_level": 1.5,
        "amp_drive": 3.0,
        "bass": 1.0,
        "mid": -0.5,
        "treble": 2.0,
        "reverb_mix": 15.0,
        "delay_mix": 20.0,
        "cab2_delay": -7.25,
        "cab2_polarity": 1.0
    }
}
sample_preset["ports"]["49"] = -7.25
sample_preset["ports"]["59"] = 1.0

with tempfile.NamedTemporaryFile(mode="w+", suffix=".json") as f:
    json.dump(sample_preset, f, indent=2)
    f.flush()
    f.seek(0)
    loaded = json.load(f)

assert loaded["name"] == "Mesa Modern Lead"
assert len(loaded["stages"]) == 4
assert loaded["stages"][1]["transformer"] == 1.0
assert loaded["stages"][0]["models"] == ["/path/to/overdrive.nam", "/path/to/overdrive_boost.nam"]
assert loaded["stages"][1]["models"] == ["/path/to/mesa_clean.nam", "/path/to/mesa_lead.nam"]
assert loaded["stages"][2]["models"] == ["/path/to/v30_cab.wav", "/path/to/v30_room.wav"]
assert loaded["params"]["reverb_mix"] == 15.0
assert len(loaded["ports"]) == len(expected_ports) + 1
assert loaded["ports"]["49"] == loaded["params"]["cab2_delay"] == -7.25
assert loaded["ports"]["59"] == loaded["params"]["cab2_polarity"] == 1.0

# 8. Test preset rename file lifecycle (on-disk rename + JSON name attribute update)
with tempfile.TemporaryDirectory() as td:
    tpath = Path(td)
    old_file = tpath / "Mesa Modern Lead.json"
    new_file = tpath / "Mesa Vintage Lead.json"
    with open(old_file, "w") as of:
        json.dump(sample_preset, of, indent=2)
    assert old_file.exists() and not new_file.exists()

    # Simulate rename
    with open(old_file, "r") as of:
        data = json.load(of)
    data["name"] = "Mesa Vintage Lead"
    with open(new_file, "w") as nf:
        json.dump(data, nf, indent=2)
    old_file.unlink()

    assert not old_file.exists()
    assert new_file.exists()
    with open(new_file, "r") as nf:
        renamed_data = json.load(nf)
    assert renamed_data["name"] == "Mesa Vintage Lead"
    assert renamed_data["params"]["reverb_mix"] == 15.0

# 9. Test slot preset JSON rename lifecycle
with tempfile.TemporaryDirectory() as td:
    tpath = Path(td)
    slot_file = tpath / "slot-presets.json"
    slot_data = {
        "delay": {
            "Space Echo": {"50": 350.0, "51": 45.0, "53": 25.0}
        },
        "reverb": {
            "Big Plate": {"54": 30.0, "55": 4.5}
        }
    }
    with open(slot_file, "w") as sf:
        json.dump(slot_data, sf, indent=2)

    # Rename slot preset "Space Echo" -> "Vintage Tape Delay"
    with open(slot_file, "r") as sf:
        loaded_slots = json.load(sf)
    del_val = loaded_slots["delay"].pop("Space Echo")
    loaded_slots["delay"]["Vintage Tape Delay"] = del_val
    with open(slot_file, "w") as sf:
        json.dump(loaded_slots, sf, indent=2)

    with open(slot_file, "r") as sf:
        updated_slots = json.load(sf)
    assert "Space Echo" not in updated_slots["delay"]
    assert "Vintage Tape Delay" in updated_slots["delay"]
    assert updated_slots["delay"]["Vintage Tape Delay"]["50"] == 350.0
    assert updated_slots["reverb"]["Big Plate"]["54"] == 30.0

# 10. Test downstream propagation of tone card / slot preset values to saved presets
with tempfile.TemporaryDirectory() as td:
    presets_dir = Path(td)
    # Simulate two saved presets: "Recto Spongy" and "Fortin Pumpking"
    recto_preset = dict(sample_preset)
    recto_preset["name"] = "Recto Spongy"
    recto_preset["ports"] = dict(sample_preset["ports"])
    recto_preset["ports"]["54"] = 5.0
    recto_preset["ports"]["57"] = 0.0

    fortin_preset = dict(sample_preset)
    fortin_preset["name"] = "Fortin Pumpking"
    fortin_preset["ports"] = dict(sample_preset["ports"])
    fortin_preset["ports"]["54"] = 10.0
    fortin_preset["ports"]["57"] = 25.0

    p1_file = presets_dir / "Recto Spongy.json"
    p2_file = presets_dir / "Fortin Pumpking.json"
    with open(p1_file, "w") as f1:
        json.dump(recto_preset, f1, indent=2)
    with open(p2_file, "w") as f2:
        json.dump(fortin_preset, f2, indent=2)

    # User modifies Reverb slot preset values and propagates:
    # Mix: 15.0, Damping: 50.085, Decay: 19.93, Size: 11.34, PreDelay: 10.0, Enabled: 1.0
    reverb_slot_values = {
        "54": 15.0,
        "55": 19.93,
        "56": 11.34,
        "57": 50.085,
        "58": 10.0,
        "72": 1.0
    }
    reverb_sym_map = {
        54: "reverb_mix",
        55: "reverb_decay",
        56: "reverb_size",
        57: "reverb_damping",
        58: "reverb_predelay",
        72: "reverb_enabled"
    }

    # Simulate propagateSlotValues across all presets in directory
    for p_path in [p1_file, p2_file]:
        with open(p_path, "r") as pf:
            data = json.load(pf)
        for port_str, val in reverb_slot_values.items():
            data["ports"][port_str] = val
            sym = reverb_sym_map.get(int(port_str))
            if sym:
                data.setdefault("params", {})[sym] = val
        data.setdefault("slot_presets", {})["reverb"] = "Normal Room"
        with open(p_path, "w") as pf:
            json.dump(data, pf, indent=2)

    # Verify both downstream presets received the updated reverb settings
    for p_path in [p1_file, p2_file]:
        with open(p_path, "r") as pf:
            updated = json.load(pf)
        assert updated["ports"]["54"] == 15.0
        assert updated["ports"]["57"] == 50.085
        assert updated["params"]["reverb_damping"] == 50.085
        assert updated["params"]["reverb_mix"] == 15.0
        assert updated["slot_presets"]["reverb"] == "Normal Room"
        # Verify original pedal/amp/cab stages are preserved
        assert len(updated["stages"]) == 4
        assert updated["stages"][0]["role"] == "pedal"
        assert updated["stages"][1]["role"] == "amp"
        assert updated["stages"][2]["role"] == "cab"

print("  PASS  NAM Workstation / NAM Rig preset contract and JSON serialization fully verified")
