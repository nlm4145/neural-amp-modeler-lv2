// RigUIState — the LV2 UI state struct (extracted verbatim from nam_rig_ui.mm).
#pragma once

#ifdef __OBJC__
#import <Cocoa/Cocoa.h>
#import <CoreImage/CoreImage.h>
#import <QuartzCore/QuartzCore.h>
#import "rig_profile_catalog.h"

#include <lv2/atom/atom.h>
#include <lv2/atom/forge.h>
#include <lv2/atom/util.h>
#include <lv2/core/lv2.h>
#include <lv2/patch/patch.h>
#include <lv2/ui/ui.h>
#include <lv2/urid/urid.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

#include "rig_knobs.h"
#include "tone_eq_link.h"
#include "rack_controls.h"
#include "power_tube_controls.h"
#include "oversample_modes.h"
#include "ir_normalization.h"
#include "model_band_limit.h"
#include "output_transformer.h"
#include "speaker_dynamics.h"
#import "rig_theme.h"
#import "rig_widgets.h"
#import "rig_tuner_workspace.h"
#include "tuner_protocol.h"
#import "rig_presets.h"

@class NAMRigUIController;
@class NAMRigWorkspace;
@class ToneBrowserController;

@protocol NAMRigWorkspaceNavigation <NSObject>
@property(nonatomic, readonly) NSInteger selectedStage;
@property(nonatomic, copy, readonly) NSString* selectedModule;
- (void)selectStage:(NSInteger)stage;
- (void)selectModule:(NSString*)key;
- (void)refreshPedalBoard;
@end

@protocol ToneBrowserCycling <NSObject>
- (void)selectPreviousTone;
- (void)selectNextTone;
@end

@interface NSObject (NAMRigPresetShortcuts)
- (void)saveCurrentPreset:(id)sender;
- (void)savePresetAs:(id)sender;
- (void)renameCurrentPreset:(id)sender;
- (void)prevPresetClicked:(id)sender;
- (void)nextPresetClicked:(id)sender;
@end

struct RigUIState {
  static inline RigUIState*& activeState() {
    static RigUIState* s_active = nullptr;
    return s_active;
  }

  std::shared_ptr<bool> isAlive = std::make_shared<bool>(true);

  RigUIState() {
    activeState() = this;
  }

  ~RigUIState() {
    if (activeState() == this) activeState() = nullptr;
    if (isAlive) *isAlive = false;
    [transformerPopover close];
    stopKeyEventMonitor();
    stopABTimer();
  }

  LV2UI_Write_Function write = nullptr;
  LV2UI_Controller controller = nullptr;
  LV2_URID_Map* map = nullptr;
  LV2_Atom_Forge forge{};
  LV2_URID eventTransfer = 0;
  LV2_URID atomObject = 0;
  LV2_URID atomPath = 0;
  LV2_URID atomURID = 0;
  LV2_URID patchGet = 0;
  LV2_URID patchSet = 0;
  LV2_URID patchProperty = 0;
  LV2_URID patchValue = 0;
  std::array<LV2_URID, 6> pathURIDs{};
  // Engine acknowledgements, not optimistic UI selections. Used for AI load verification.
  std::array<std::string, 6> confirmedPaths{};
  std::array<uint64_t, 6> pathResponseSerial{};
  // Only stages contributing to the live signal need matching paths for a
  // paired take. A bypassed stage may retain an old/unconfirmed selection.
  int unconfirmedRecordingStage() const {
    for (size_t s = 0; s < selectedPaths.size(); ++s) {
      const bool enabled = powerButtons[s] ? powerButtons[s].state == NSControlStateValueOn : s < 3;
      if (enabled && selectedPaths[s] != confirmedPaths[s]) return static_cast<int>(s);
    }
    return -1;
  }
  LV2_URID atomFloat = 0;
  LV2_URID tunerNoteURID = 0;
  LV2_URID tunerCentsURID = 0;
  LV2_URID tunerLiveURID = 0, tunerConfidenceURID = 0, tunerLevelURID = 0;
  LV2_URID tunerToneURID = 0, tunerToneGainURID = 0;
  LV2_URID metronomeEnableURID = 0, metronomeBpmURID = 0, metronomeBeatsURID = 0;
  LV2_URID metronomeSubdivisionURID = 0, metronomeAccentURID = 0, metronomeGainURID = 0;
  LV2_URID metronomeBeatURID = 0;
  LV2_URID inputDbURID = 0;
  LV2_URID preAmpDbURID = 0;
  LV2_URID postAmpDbURID = 0;
  LV2_URID outputDbURID = 0;

  // Input level meter (title bar): dBFS readout + bar with peak-hold color.
  static constexpr CFAbsoluteTime kMeterUiIntervalSec = 0.033; // 30 fps smooth meter updates
  __strong NSTextField* inDbLabel = nil;
  __strong NSView* inDbBar = nil;
  __strong NSLayoutConstraint* inDbBarWidth = nil;
  float lastInputDb = -120.0f;
  CFAbsoluteTime lastInputDbUiTime = 0.0;
  CFAbsoluteTime lastInputClipTime = 0.0;
  bool inputDbUpdatePending = false;

  // Pre-amp level meter (between pedal and amp): dBFS readout + hardware meter.
  float lastPreAmpDb = -120.0f;

  // Post-amp level meter (between amp and cab): dBFS readout + hardware meter.
  float lastPostAmpDb = -120.0f;

  // Output level meter: dBFS readout + bar with peak-hold color.
  __strong NSTextField* outDbLabel = nil;
  __strong NSView* outDbBar = nil;
  __strong NSLayoutConstraint* outDbBarWidth = nil;
  float lastOutputDb = -120.0f;
  CFAbsoluteTime lastOutputDbUiTime = 0.0;
  CFAbsoluteTime lastOutputClipTime = 0.0;
  bool outputDbUpdatePending = false;

  // Stage decibel readers across the main cards row (0: IN, 1: PRE, 2: POST, 3: OUT).
  std::array<__strong RigStageMeterView*, 4> stageMeters{};

  // Mute on tune setting
  bool muteOnTune = true;
  float unmutedOutputLevel = 0.0f;
  // True while the output is held at -80 dB by the tuner. Guards against a
  // second mute capturing the muted knob (NSSlider clamps -80 to its -20 dB
  // minimum) as the level to restore.
  bool tunerMuted = false;
  __strong NSButton* muteOnTuneButton = nil;

  // Main thread only. Idempotent: repeated calls never overwrite the saved level.
  void muteOutputForTuner() {
    if (tunerMuted) return;
    for (size_t k = 0; k < kRigKnobCount; ++k) {
      if (kRigKnobPorts[k] == 5) {
        NSSlider* outK = knobs[k] ?: deckKnobs[k];
        if (outK) unmutedOutputLevel = outK.floatValue;
        break;
      }
    }
    tunerMuted = true;
    sendControl(5, -80.0f);
    updateControl(5, -80.0f);
  }

  // Main thread only. No-op unless the tuner muted the output.
  void restoreOutputAfterTuner() {
    if (!tunerMuted) return;
    tunerMuted = false;
    sendControl(5, unmutedOutputLevel);
    updateControl(5, unmutedOutputLevel);
  }

  // Lower Studio Deck inside expansionSlot
  __strong NSView* deckContainer = nil;
  __strong NSArray<RigButton*>* deckTabButtons = nil;
  __strong NSArray<NSView*>* deckTabPanes = nil;
  NSInteger activeDeckTab = 1;

  // Deck knobs mirror the continuous DSP parameters:
  std::array<__strong NSSlider*, kRigKnobCount> deckKnobs{};
  std::array<__strong NSTextField*, kRigKnobCount> deckValueLabels{};
  std::array<bool, kRigKnobCount> deckKnobFieldEditing{};

  std::array<float, NAMRig::kRackCount> rackControls = NAMRig::kRackControlDefaults;
  std::array<__strong RigButton*, NAMRig::kRackCount> rackButtons{};

  // Live hardware visualizers for the studio deck:
  __strong NAMCompressorVisualizer* compressorVisualizer = nil;
  __strong RigButton* compressorButton = nil;
  float compressorEnabled = 1.0f;
  __strong NAMCompressorVisualizer* postCompressorVisualizer = nil;
  __strong RigButton* postCompressorButton = nil;
  float postCompressorEnabled = 1.0f;
  __strong NAMDelayTapVisualizer* delayVisualizer = nil;
  __strong NAMReverbDecayVisualizer* reverbVisualizer = nil;
  __strong NAMSpatialAcousticVisualizer* spatialVisualizer = nil;
  __strong NAMPowerStageVisualizer* powerVisualizer = nil;
  int powerTubeProfile = NAMRig::PowerTube::kCaptured;
  float powerTubeCharacter = NAMRig::kPowerTubeCharacterDefault;
  __strong NSPopUpButton* powerTubePopup = nil;
  __strong NAMPowerTubeVisualizer* powerTubeVisualizer = nil;
  __strong NAMSculptVisualizer* sculptVisualizer = nil;
  __strong RigButton* boostButton = nil;
  float boostEnabled = 1.0f;
  int boostVoicing = 0;
  __strong NSPopUpButton* boostVoicingPopup = nil;
  int dropPitch = 0;
  // Every Drop Pitch dropdown (Studio Pro Deck header and Input workspace).
  __strong NSMutableArray<NSPopUpButton*>* dropPitchPopups = [NSMutableArray array];
  // A/B switch for the low-pass in front of oversampled NAM models. It is a
  // listening choice for the whole rig, so presets do not store or recall it.
  bool modelBandLimit = false;
  int modelBandLimitSlope = NAMRig::ModelBandLimit::kDefaultSlope;
  __strong NSMutableArray<NSButton*>* modelBandLimitButtons = [NSMutableArray array];
  __strong NSMutableArray<NSPopUpButton*>* modelBandLimitSlopePopups = [NSMutableArray array];
  __strong NSMutableArray<NSView*>* modelBandLimitDetailViews = [NSMutableArray array];
  __strong NSMutableArray<NSTextField*>* modelBandLimitStatusLabels = [NSMutableArray array];
  __strong NSPopUpButton* hfFilterPresetPopup = nil;
  __strong NAMBoostVisualizer* boostVisualizer = nil;
  // Sculpt's knob row pages between EQ (Bright/Input EQ/Mid Push) and the
  // overdrive (Drive/Tone/Level); the OD tab shows a dot while Drive is on.
  __strong NSView* sculptEqKnobs = nil;
  __strong NSView* sculptOdKnobs = nil;
  std::array<__strong RigButton*, 2> sculptPageButtons{};
  bool sculptShowsOverdrive = false;
  __strong NAMTransformerVisualizer* transformerVisualizer = nil;
  std::array<__strong NSTextField*, 4> transformerSpecLabels{};
  std::array<bool, 4> transformerSpecEditing{};
  int transformerProfile = NAMRig::OutputTransformer::kCaptured;
  NAMRig::TransformerAdjustments transformerAdjustments = NAMRig::kTransformerControlDefaults;
  __strong NSPopover* transformerPopover = nil;
  std::array<__strong NSSlider*, NAMRig::kTransformerControlCount> transformerSliders{};
  std::array<__strong NSTextField*, NAMRig::kTransformerControlCount> transformerFields{};
  std::array<bool, NAMRig::kTransformerControlCount> transformerFieldEditing{};
  __strong NAMSpeakerDynamicsVisualizer* speakerVisualizer = nil;
  __strong NAMCabConsoleVisualizer* cabConsoleVisualizer = nil;
  // Graph pins (Sculpt / Transformer / Cab Console): logical values for preset
  // and A/B capture, plus the editors drawn over each graph.
  NAMRig::ToneKnobGains toneEqKnobValues{};
  bool syncingToneEq = false;
  bool toneEqShowsGraphic = false;
  void showToneEqView(bool graphic) {
    toneEqShowsGraphic = graphic;
    toneEqKnobView.hidden = graphic;
    toneEqGraphView.hidden = !graphic;
    toneEqModeSwitch.selectedSegment = graphic ? 1 : 0;
  }
  void synchronizeToneEq(bool fromGraphic) {
    if (syncingToneEq) return;
    syncingToneEq = true;
    if (fromGraphic) {
      NAMRig::ToneLeverGains gains;
      for (size_t b = 0; b < gains.size(); ++b)
        gains[b] = toneEqControls[1 + b * NAMRig::kPinEqBandParams + NAMRig::kPinGain];
      const auto knobs = NAMRig::toneKnobsFromLevers(gains);
      for (size_t i = 0; i < knobs.size(); ++i) {
        sendControl(12 + i, knobs[i]);
        updateControl(12 + i, knobs[i]);
      }
    } else {
      const auto gains = NAMRig::toneLeversFromKnobs(toneEqKnobValues);
      for (size_t b = 0; b < gains.size(); ++b) {
        const uint32_t port = NAMRig::toneEqPort(b, NAMRig::kPinGain);
        sendControl(port, gains[b]);
        updateControl(port, gains[b]);
      }
    }
    // The mode port recalls the last edited audio source. View changes never
    // rewrite it, so inspecting the other controls cannot change the sound.
    sendControl(NAMRig::kToneEqModePort, fromGraphic ? 1 : 0);
    updateControl(NAMRig::kToneEqModePort, fromGraphic ? 1 : 0);
    syncingToneEq = false;
  }
  std::array<float, NAMRig::kToneEqControlCount> toneEqControls = NAMRig::toneEqDefaults();
  std::array<__strong NSSlider*, NAMRig::kToneEqBandCount> toneEqLevers{};
  std::array<__strong NSTextField*, NAMRig::kToneEqBandCount> toneEqLeverValues{};
  __strong NSView* toneEqKnobView = nil;
  __strong NSView* toneEqGraphView = nil;
  __strong NSSegmentedControl* toneEqModeSwitch = nil;
  std::array<float, NAMRig::kPinEqPortCount> pinEqControls = NAMRig::pinEqDefaults();
  std::array<__strong NAMPinEQEditor*, NAMRig::kPinEqPaneCount> pinEditors{};
  __strong RigButton* cab2PolarityButton = nil;
  bool cab2PolarityInverted = false;
  __strong RigButton* spatialCenterBlendButton = nil;
  bool spatialCenterBlend = false;
  __strong RigButton* cabIrAutoTrimButton = nil;
  bool cabIrAutoTrim = false;
  __strong RigButton* cabAutoAlignButton = nil;

  void selectDeckTab(NSInteger index) {
    auto alive = this->isAlive;
    auto select = ^{
      if (!alive || !*alive) return;
      const NSInteger prevTab = activeDeckTab;
      activeDeckTab = index;
      for (NSInteger i = 0; i < (NSInteger)deckTabButtons.count; ++i) {
        RigButton* b = deckTabButtons[(NSUInteger)i];
        b.state = (i == index) ? NSControlStateValueOn : NSControlStateValueOff;
        b.primary = (i == index);
        b.needsDisplay = YES;
      }
      for (NSInteger i = 0; i < (NSInteger)deckTabPanes.count; ++i) {
        NSView* pane = deckTabPanes[(NSUInteger)i];
        pane.hidden = (i != index);
      }
      if (index == 0) {
        // Switched to Tuner tab (index 0): activate tuner DSP
        sendControl(16, 1.0f);
        if (tunerButton) {
          tunerButton.state = NSControlStateValueOn;
          tunerButton.contentTintColor = rigText();
          if ([tunerButton respondsToSelector:@selector(setPrimary:)]) {
            ((RigButton*)tunerButton).primary = YES;
          }
          tunerButton.needsDisplay = YES;
        }
        if (tunerPanel) tunerPanel.hidden = NO;
        if (muteOnTune) muteOutputForTuner();
        [tunerWorkspace setTunerActive:YES];
      } else if (prevTab == 0) {
        [tunerWorkspace setTunerActive:NO];
        // Leaving Tuner tab (index 0): disable tuner DSP and restore output if muted
        sendControl(16, 0.0f);
        if (tunerButton) {
          tunerButton.state = NSControlStateValueOff;
          tunerButton.contentTintColor = rigDimText();
          if ([tunerButton respondsToSelector:@selector(setPrimary:)]) {
            ((RigButton*)tunerButton).primary = NO;
          }
          tunerButton.needsDisplay = YES;
        }
        if (tunerPanel) tunerPanel.hidden = YES;
        // Restore whenever the tuner muted, even if Mute was switched off since.
        restoreOutputAfterTuner();
        if (tunerNoteLabel) {
          tunerNoteLabel.stringValue = @"—";
          tunerNoteLabel.textColor = rigText();
        }
        if (tunerCentsLabel) {
          tunerCentsLabel.stringValue = @"";
          tunerCentsLabel.textColor = rigDimText();
        }
        if (tunerNeedle) tunerNeedle.hidden = YES;
      }
      if (!syncingWorkspaceNavigation && workspace) {
        syncingWorkspaceNavigation = true;
        switch (index) {
          case 0: [workspace selectStage:4]; [workspace selectModule:@"tuner"]; break;
          case 1: [workspace selectStage:0]; [workspace selectModule:@"compressor"]; break;
          case 2: [workspace selectStage:2]; [workspace selectModule:@"power"]; break;
          case 3: [workspace selectStage:3]; [workspace selectModule:@"cablab"]; break;
          case 4: [workspace selectStage:4]; [workspace selectModule:@"postcomp"]; break;
          default: break;
        }
        syncingWorkspaceNavigation = false;
      }
    };
    // Keep the selected tab, visible pane and tuner routing in one transaction.
    // Main-thread clicks must not wait for a later run-loop drain; background
    // requests still serialize their complete transitions on the main queue.
    if ([NSThread isMainThread]) select();
    else dispatch_async(dispatch_get_main_queue(), select);
  }

  // Per-stage oversample mode dropdowns (ports 20/21: None / True 2x / 4x / 8x / 16x / 32x).
  __strong NSPopUpButton* stageOsPopup[2] = {nil, nil};  // pedal, amp
  __strong NSButton* ampOsAbBtn = nil;
  int ampOsCurrentMode = NAMRig::kOversampleTrue8;
  int ampOsAltMode = NAMRig::kOversampleTrue32;

  static int canonicalOversampleMode(int mode) {
    return NAMRig::oversampleModeFromMenuIndex(NAMRig::oversampleMenuIndexFromMode(mode));
  }

  static NSString* oversampleShortLabel(int mode) {
    switch (canonicalOversampleMode(mode)) {
      case NAMRig::kOversampleNone:   return @"Off";
      case NAMRig::kOversampleTrue2:  return @"2x";
      case NAMRig::kOversampleTrue4:  return @"4x";
      case NAMRig::kOversampleTrue8:  return @"8x";
      case NAMRig::kOversampleTrue16: return @"16x";
      default:                        return @"32x";
    }
  }

  static NSString* oversampleFullLabel(int mode) {
    switch (canonicalOversampleMode(mode)) {
      case NAMRig::kOversampleNone:   return @"None (Off)";
      case NAMRig::kOversampleTrue2:  return @"True 2x";
      case NAMRig::kOversampleTrue4:  return @"True 4x";
      case NAMRig::kOversampleTrue8:  return @"True 8x";
      case NAMRig::kOversampleTrue16: return @"True 16x";
      default:                        return @"True 32x";
    }
  }

  void updateAmpOsAbButton() {
    ampOsCurrentMode = canonicalOversampleMode(ampOsCurrentMode);
    ampOsAltMode = canonicalOversampleMode(ampOsAltMode);
    if (ampOsAltMode == ampOsCurrentMode) {
      ampOsAltMode = (ampOsCurrentMode == NAMRig::kOversampleTrue32)
          ? NAMRig::kOversampleTrue8
          : NAMRig::kOversampleTrue32;
    }
    if (!ampOsAbBtn) return;
    ampOsAbBtn.title = [NSString stringWithFormat:@"⇄ %@", oversampleShortLabel(ampOsAltMode)];
    ampOsAbBtn.state = (ampOsCurrentMode > ampOsAltMode)
        ? NSControlStateValueOn
        : NSControlStateValueOff;
    ampOsAbBtn.toolTip = [NSString stringWithFormat:
        @"Amp Oversampling A/B Toggle — Active: %@ · Alternate: %@. "
        @"Click to flip between them. Right-click to choose a different alternate rate.",
        oversampleFullLabel(ampOsCurrentMode),
        oversampleFullLabel(ampOsAltMode)];
    ampOsAbBtn.needsDisplay = YES;
  }
  __strong NSPopUpButton* irNormPopup = nil;
  __strong NSPopUpButton* transformerPopup = nil;  // amp output iron, port 30
  __strong NSPopover* ampAdvancedPopover = nil;
  __strong NSPopUpButton* speakerProfilePopup = nil;
  __strong NSPopUpButton* deckTransformerPopup = nil;
  __strong NSPopUpButton* deckSpeakerProfilePopup = nil;
  __strong NSPopUpButton* deckSpeakerBProfilePopup = nil;
  int speakerBProfile = NAMRig::SpeakerDynamics::kMatchCabA;
  __strong NSPopUpButton* cabLowCutSlopePopup = nil;
  __strong NSPopUpButton* cabHighCutSlopePopup = nil;
  int cabLowCutSlope = NAMRig::kCabCutSlope12;
  int cabHighCutSlope = NAMRig::kCabCutSlope12;
  __strong NSPopover* speakerPopover = nil;
  __strong NSPopover* effectsPopover = nil;
  __strong NSPopover* aiCopilotPopover = nil;
  __strong NSButton* aiCopilotBtn = nil;

  __strong id<NAMRigTunerDisplay> tunerWorkspace = nil;

  void sendTunerProperty(LV2_URID property, float value) {
    if (!property || !write || !std::isfinite(value)) return;
    alignas(LV2_Atom_Object) uint8_t buffer[128]{};
    LV2_Atom_Forge local;
    lv2_atom_forge_init(&local, map);
    lv2_atom_forge_set_buffer(&local, buffer, sizeof(buffer));
    LV2_Atom_Forge_Frame frame;
    lv2_atom_forge_object(&local, &frame, 0, patchSet);
    lv2_atom_forge_key(&local, patchProperty); lv2_atom_forge_urid(&local, property);
    lv2_atom_forge_key(&local, patchValue); lv2_atom_forge_float(&local, value);
    lv2_atom_forge_pop(&local, &frame);
    const auto* atom = reinterpret_cast<const LV2_Atom*>(buffer);
    write(controller, 0, lv2_atom_total_size(atom), eventTransfer, buffer);
  }

  // Tuner UI: master toggle + readout elements in Pro Studio Deck tab 0.
  __strong NSButton* tunerButton = nil;
  __strong NSView* tunerPanel = nil;
  __strong NSTextField* tunerNoteLabel = nil;
  __strong NSTextField* tunerCentsLabel = nil;
  __strong NSImageView* tunerNeedle = nil;
  __strong NSLayoutConstraint* tunerNeedleLeading = nil;  // constant = pixel offset
  float lastTunerNote = -1.0f;
  float lastTunerCents = 0.0f;

  // Redraw the readout from lastTunerNote/lastTunerCents. Called on the main
  // thread from portEvent.
  void updateTunerDisplay() {
    auto alive = this->isAlive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!alive || !*alive) return;
      if (activeDeckTab != 0) return;
      if (!tunerPanel || tunerPanel.hidden) return;
      if (tunerButton && tunerButton.state != NSControlStateValueOn) return;
      if (tunerWorkspace) {
        [tunerWorkspace updateLegacyNote:lastTunerNote cents:lastTunerCents];
        return;
      }
      if (lastTunerNote < 0) {
        tunerNoteLabel.stringValue = @"—";
        tunerNoteLabel.textColor = rigText();
        tunerCentsLabel.stringValue = @"";
        tunerNeedle.hidden = YES;
        return;
      }
      static NSString* const kNames[] = {@"C", @"C#", @"D", @"D#", @"E", @"F",
                                         @"F#", @"G", @"G#", @"A", @"A#", @"B"};
      const int n = (int)(lastTunerNote + 0.5f);
      tunerNoteLabel.stringValue = [NSString stringWithFormat:@"%@%d",
                                    kNames[((n % 12) + 12) % 12], n / 12 - 1];
      const bool inTune = std::fabs(lastTunerCents) <= 5.0f;
      if (std::fabs(lastTunerCents) <= 2.0f) {
        tunerCentsLabel.stringValue = [NSString stringWithFormat:@"%+d¢  ● IN TUNE",
                                       (int)std::lround(lastTunerCents)];
      } else if (lastTunerCents > 2.0f) {
        tunerCentsLabel.stringValue = [NSString stringWithFormat:@"%+d¢ (SHARP)",
                                       (int)std::lround(lastTunerCents)];
      } else {
        tunerCentsLabel.stringValue = [NSString stringWithFormat:@"%+d¢ (FLAT)",
                                       (int)std::lround(lastTunerCents)];
      }
      tunerNoteLabel.textColor = inTune ? rigGreen() : rigText();
      tunerCentsLabel.textColor = inTune ? rigGreen() : (std::fabs(lastTunerCents) <= 15.0f ? rigOrange() : rigDimText());
      tunerNeedle.layer.backgroundColor = (inTune ? rigGreen() : rigOrange()).CGColor;
      tunerNeedle.hidden = NO;
      // Needle across ±50 cents: middle of the meter = in tune.
      NSView* meter = tunerNeedle.superview;
      const CGFloat needleW = tunerNeedle.bounds.size.width > 0 ? tunerNeedle.bounds.size.width : 6.0;
      const CGFloat w = meter.bounds.size.width - needleW;
      if (w > 0) {
        tunerNeedleLeading.constant = (lastTunerCents + 50.0f) / 100.0f * w;
      }
    });
  }

  void applyInputDbDisplayNow() {
    if (!inDbLabel) return;
    const float db = lastInputDb;
    const float clamped = db < -60.0f ? -60.0f : (db > 0.0f ? 0.0f : db);
    inDbLabel.stringValue = db <= -119.0f ? @"  —  dB"
        : [NSString stringWithFormat:@"%+.1f dB", db];
    const CGFloat frac = (clamped + 60.0f) / 60.0f;
    if (inDbBarWidth) inDbBarWidth.constant = 110.0 * frac;
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (db > -1.0f) lastInputClipTime = now;
    const bool isClipping = (db > -1.0f) || (now - lastInputClipTime < 0.8);
    NSColor* fill = isClipping ? [NSColor colorWithSRGBRed:0.92 green:0.26 blue:0.21 alpha:1.0]
                  : db > -6.0f  ? [NSColor colorWithSRGBRed:1.00 green:0.55 blue:0.25 alpha:1.0]
                                : rigAccent();
    if (inDbBar) inDbBar.layer.backgroundColor = fill.CGColor;
  }

  // Redraw the input meter: instant attack on peaks, 30 fps smooth decay.
  void updateInputDbDisplay(float newDb) {
    if (!std::isfinite(newDb)) return;
    auto alive = this->isAlive;
    auto update = ^{
      if (!alive || !*alive) return;
      const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
      if (newDb > lastInputDb || (now - lastInputDbUiTime >= kMeterUiIntervalSec)) {
        lastInputDb = newDb;
        lastInputDbUiTime = now;
        applyInputDbDisplayNow();
        return;
      }
      lastInputDb = newDb;
      if (!inputDbUpdatePending) {
        inputDbUpdatePending = true;
        const double remain = std::max(0.01, kMeterUiIntervalSec - (now - lastInputDbUiTime));
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(remain * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
          if (!alive || !*alive) return;
          inputDbUpdatePending = false;
          lastInputDbUiTime = CFAbsoluteTimeGetCurrent();
          applyInputDbDisplayNow();
        });
      }
    };
    if ([NSThread isMainThread]) update();
    else dispatch_async(dispatch_get_main_queue(), update);
  }

  void updateStageMeter(size_t stage, float db) {
    if (stage >= stageMeters.size() || !std::isfinite(db)) return;
    auto alive = this->isAlive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!alive || !*alive) return;
      // Preserve each delivered peak; the widget timer throttles only drawing.
      if (stageMeters[stage]) [stageMeters[stage] setLevelDb:db];
      switch (stage) {
        case 0: updateInputDbDisplay(db); break;
        case 1: lastPreAmpDb = db; break;
        case 2: lastPostAmpDb = db; break;
        case 3: updateOutputDbDisplay(db); break;
      }
    });
  }

  void applyOutputDbDisplayNow() {
    if (!outDbLabel) return;
    const float db = lastOutputDb;
    const float clamped = db < -60.0f ? -60.0f : (db > 0.0f ? 0.0f : db);
    outDbLabel.stringValue = db <= -119.0f ? @"  —  dB"
        : [NSString stringWithFormat:@"%+.1f dB", db];
    const CGFloat frac = (clamped + 60.0f) / 60.0f;
    if (outDbBarWidth) outDbBarWidth.constant = 110.0 * frac;
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (db > -0.5f) lastOutputClipTime = now;
    const bool isClipping = (db > -0.5f) || (now - lastOutputClipTime < 0.8);
    NSColor* fill = isClipping ? [NSColor colorWithSRGBRed:0.95 green:0.20 blue:0.18 alpha:1.0]
                  : db > -4.0f  ? [NSColor colorWithSRGBRed:1.00 green:0.60 blue:0.20 alpha:1.0]
                                : [NSColor colorWithSRGBRed:0.20 green:0.80 blue:0.95 alpha:1.0];
    if (outDbBar) outDbBar.layer.backgroundColor = fill.CGColor;
  }

  // Redraw the output meter: instant attack on peaks, 30 fps smooth decay.
  void updateOutputDbDisplay(float newDb) {
    if (!std::isfinite(newDb)) return;
    auto alive = this->isAlive;
    auto update = ^{
      if (!alive || !*alive) return;
      const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
      if (newDb > lastOutputDb || (now - lastOutputDbUiTime >= kMeterUiIntervalSec)) {
        lastOutputDb = newDb;
        lastOutputDbUiTime = now;
        applyOutputDbDisplayNow();
        return;
      }
      lastOutputDb = newDb;
      if (!outputDbUpdatePending) {
        outputDbUpdatePending = true;
        const double remain = std::max(0.01, kMeterUiIntervalSec - (now - lastOutputDbUiTime));
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(remain * NSEC_PER_SEC)),
                       dispatch_get_main_queue(), ^{
          if (!alive || !*alive) return;
          outputDbUpdatePending = false;
          lastOutputDbUiTime = CFAbsoluteTimeGetCurrent();
          applyOutputDbDisplayNow();
        });
      }
    };
    if ([NSThread isMainThread]) update();
    else dispatch_async(dispatch_get_main_queue(), update);
  }

  void updateOutputDbDisplay() {
    updateOutputDbDisplay(lastOutputDb);
  }

  __strong NSView* view = nil;
  __weak NSView* parent = nil;
  __strong id<NAMRigWorkspaceNavigation> workspace = nil;
  bool syncingWorkspaceNavigation = false;
  __strong NAMRigUIController* uiController = nil;
  __strong ToneBrowserController* browserController = nil;
  std::array<__strong NSTextField*, 6> pathLabels{};
  std::array<__strong NSButton*, 6> powerButtons{};
  std::array<__strong NSImageView*, 6> stageImages{};
  std::array<uint64_t, 6> stageThumbGeneration{};
  std::array<__strong RigPanel*, 3> stageCards{};
  NSInteger selectedStageIndex = -1;
  std::array<__strong NSTextField*, 3> stageHeaderArchBadges{};
  std::array<__strong NSTextField*, 6> stageArchBadges{};
  // auto-cab is always on — no toggle or status label needed
  std::array<__strong NSSlider*, kRigKnobCount> knobs{};
  std::array<__strong NSTextField*, kRigKnobCount> valueLabels{};
  __strong NSView* pedalInputKnobCell = nil;
  __strong NSLevelIndicator* outputReductionMeter = nil;
  __strong NSTextField* outputReductionLabel = nil;
  // Editable knob value boxes: while the user is typing in one, host-driven
  // updates must not clobber that field (index = kRigKnobPorts index).
  std::array<bool, kRigKnobCount> knobFieldEditing{};
  std::array<__strong RigPopUpButton*, 6> modelPickers{};  // per-stage model selector in each tile
  LV2UI_Resize* hostResize = nullptr;
  CGFloat zoom = 1.0;
  NSComboBox* zoomControl = nil;
  __strong NSView* rigContent = nil;   // the Auto Layout container that fills the window

  // Tabbed panes: Rig (tab 0), Tone3000 (tab 1), and AI Tone Matcher (tab 2).
  __strong NSView* headerBar = nil;
  __strong NSView* rigHeaderGroup = nil;
  __strong NSView* rigPane = nil;
  __strong NSView* tonePane = nil;
  __strong NSView* aiPane = nil;
  __strong RigButton* rigTabBtn = nil;
  __strong RigButton* toneTabBtn = nil;
  __strong RigButton* aiTabBtn = nil;
  NSInteger activeTab = 0;

  void selectTab(NSInteger tab) {
    activeTab = tab;
    auto alive = this->isAlive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!alive || !*alive) return;
      if (rigTabBtn) {
        rigTabBtn.state = (tab == 0) ? NSControlStateValueOn : NSControlStateValueOff;
        rigTabBtn.needsDisplay = YES;
      }
      if (toneTabBtn) {
        toneTabBtn.state = (tab == 1) ? NSControlStateValueOn : NSControlStateValueOff;
        toneTabBtn.needsDisplay = YES;
      }
      if (aiTabBtn) {
        aiTabBtn.state = (tab == 2) ? NSControlStateValueOn : NSControlStateValueOff;
        aiTabBtn.needsDisplay = YES;
      }
      if (rigHeaderGroup) rigHeaderGroup.hidden = (tab != 0);
      if (rigPane) rigPane.hidden = (tab != 0);
      if (tonePane) tonePane.hidden = (tab != 1);
      if (aiPane) aiPane.hidden = (tab != 2);
      if (tab != 0) {
        selectedStageIndex = -1;
        for (size_t s = 0; s < stageCards.size(); ++s) {
          if (stageCards[s]) stageCards[s].showsSelection = NO;
        }
        for (size_t s = 0; s < modelPickers.size(); ++s) {
          if (modelPickers[s]) modelPickers[s].showsSelection = NO;
        }
      }
      id ctrl = (id)uiController;
      if (tab == 2 && ctrl && [ctrl respondsToSelector:@selector(prepareAITonePage)]) {
        [ctrl performSelector:@selector(prepareAITonePage)];
      }
    });
  }

  // Preset management: title bar dropdown, quick prev/next, and quick save.
  __strong NSPopUpButton* presetPopup = nil;
  __strong NSButton* prevPresetBtn = nil;
  __strong NSButton* nextPresetBtn = nil;
  __strong NSButton* savePresetBtn = nil;
  __strong RigPresetManager* presetManager = nil;

  // Hands-free A/B preset compare: alternates between the active preset (A =
  // whatever is in the main preset window) and a memorized B preset, driven
  // by a UI-side timer so the player can audition while playing (no clicks).
  // When the active preset is modified, B defaults to "<currentPreset> *" so
  // the user can immediately A/B the saved preset against their modified edits,
  // while still allowing any other saved preset to be chosen from Menu B.
  // NSTimer must be invalidated before teardown (cleanup() calls stopAB()).
  __strong NSPopUpButton* abPresetB = nil;
  __strong NSSlider* abIntervalSlider = nil;
  __strong NSTextField* abIntervalLabel = nil;
  __strong NSButton* abCycleBtn = nil;
  __strong NSTextField* abStatusLabel = nil;
  __strong NSTimer* abTimer = nil;
  __strong RigPreset* abModifiedPreset = nil;  // live snapshot of "<currentPresetName> *"
  NSString* abNameA = nil;   // snapshot of the active preset taken at START
  NSString* abNameB = nil;   // B slot memorized from the B dropdown
  double abIntervalSec = 4.0;
  bool abShowingA = true;
  bool abCycling = false;
  bool abUserChoseB = false;     // true only when the user manually selects a different preset in Menu B
  bool abApplyingCycle = false;  // suppresses markModified() while applying a preset or cycling A/B

  static NSString* abModifiedToken() {
    return @"__AB_MODIFIED__";
  }

  void captureModifiedABState() {
    if (!presetManager || abApplyingCycle) return;
    if (abCycling && abShowingA) return;
    NSString* cur = presetManager.currentPresetName ?: @"Default Rig";
    abModifiedPreset = [RigPreset captureFromState:this name:[cur stringByAppendingString:@" *"]];
  }

  void markModified() {
    if (!presetManager || abApplyingCycle) return;
    BOOL wasModified = presetManager.isModified;
    presetManager.isModified = YES;
    captureModifiedABState();
    BOOL missingModItem = abPresetB && ([abPresetB indexOfItemWithRepresentedObject:abModifiedToken()] < 0);
    if (!wasModified || missingModItem) {
      if (!wasModified && !abUserChoseB) abUserChoseB = false;
      updatePresetDisplayTitle();
    } else if (!abUserChoseB && abPresetB) {
      NSString* cur = presetManager.currentPresetName ?: @"Default Rig";
      NSInteger idx = [abPresetB indexOfItemWithRepresentedObject:abModifiedToken()];
      if (idx >= 0) {
        [abPresetB itemAtIndex:idx].title = [cur stringByAppendingString:@" *"];
        if (abPresetB.indexOfSelectedItem != idx) {
          [abPresetB selectItemAtIndex:idx];
        }
        abNameB = abModifiedToken();
        updateABStatus();
      }
    }
  }

  void applyPresetByName(NSString* name) {
    if (!name.length || !presetManager || !uiController) return;
    abApplyingCycle = true;
    RigPreset* preset = [presetManager loadPresetNamed:name];
    if (preset) {
      [preset applyToState:this];
      updatePresetDisplayTitle();
    }
    abApplyingCycle = false;
  }

  // Cycle apply: loads the preset's DSP state WITHOUT touching
  // currentPresetName or the main preset window. This keeps A (main window)
  // and B (B dropdown) fixed while cycling, so they never collapse onto the
  // same value — only the status readout flips to show the sounding side.
  void abApplyCycle(NSString* name) {
    if (!name.length || !presetManager) return;
    abApplyingCycle = true;
    if ([name isEqualToString:abModifiedToken()]) {
      if (abModifiedPreset) [abModifiedPreset applyToState:this];
    } else {
      NSString* path = [presetManager pathForPresetNamed:name];
      RigPreset* preset = (path.length && [[NSFileManager defaultManager] fileExistsAtPath:path])
          ? [RigPreset loadFromFile:path] : nil;
      if (preset) [preset applyToState:this];
    }
    abApplyingCycle = false;
  }

  // Drives the A/B cycle and the status readout. Runs on the main thread.
  void abTick() {
    if (!abCycling) return;
    abShowingA = !abShowingA;
    if (abShowingA) {
      if (presetManager && presetManager.isModified && abModifiedPreset &&
          ![abNameB isEqualToString:abModifiedToken()]) {
        abApplyCycle(abModifiedToken());
      } else {
        abApplyCycle(abNameA);
      }
    } else {
      abApplyCycle(abNameB);
    }
    updateABStatus();
  }

  static void applyABDropdownHighlight(NSPopUpButton* popup, bool highlighted) {
    if (!popup) return;
    popup.wantsLayer = YES;
    if (highlighted) {
      CIFilter* tint = [CIFilter filterWithName:@"CIColorMatrix"];
      if (tint) {
        [tint setDefaults];
        [tint setValue:[CIVector vectorWithX:1.0 Y:0.0 Z:0.0 W:0.0] forKey:@"inputRVector"];
        [tint setValue:[CIVector vectorWithX:0.0 Y:0.86 Z:0.0 W:0.0] forKey:@"inputGVector"];
        [tint setValue:[CIVector vectorWithX:0.0 Y:0.0 Z:0.22 W:0.0] forKey:@"inputBVector"];
        [tint setValue:[CIVector vectorWithX:0.0 Y:0.0 Z:0.0 W:1.0] forKey:@"inputAVector"];
        [tint setValue:[CIVector vectorWithX:0.0 Y:0.0 Z:0.0 W:0.0] forKey:@"inputBiasVector"];
        popup.contentFilters = @[tint];
      }
    } else if (popup.contentFilters.count > 0) {
      popup.contentFilters = @[];
    }
    [popup setNeedsDisplay:YES];
  }

  void updateABStatus() {
    applyABDropdownHighlight(presetPopup, abCycling && abShowingA);
    applyABDropdownHighlight(abPresetB, abCycling && !abShowingA);
    if (!abStatusLabel) return;
    NSString* showing = abShowingA ? @"A" : @"B";
    NSString* name = abShowingA ? abNameA : abNameB;
    if ([name isEqualToString:abModifiedToken()]) {
      NSString* cur = presetManager ? (presetManager.currentPresetName ?: @"Default Rig") : @"Default Rig";
      name = [cur stringByAppendingString:@" *"];
    }
    if (!name.length) name = @"—";
    abStatusLabel.stringValue = abCycling
        ? [NSString stringWithFormat:@"%@: %@", showing, name]
        : @"A/B idle";
  }

  static void buildPresetTree(NSMenu* targetMenu,
                              NSArray<NSString*>* names,
                              id target,
                              SEL action,
                              NSString* cur) {
    NSMutableDictionary* root = [NSMutableDictionary dictionary];
    root[@"__presets__"] = [NSMutableArray array];

    for (NSString* p in names) {
      if ([p isEqualToString:@"Default Rig"]) continue;
      NSArray<NSString*>* parts = [p componentsSeparatedByString:@"/"];
      NSMutableDictionary* curr = root;
      for (NSUInteger i = 0; i < parts.count - 1; ++i) {
        NSString* part = parts[i];
        if (!curr[part]) {
          NSMutableDictionary* nextNode = [NSMutableDictionary dictionary];
          nextNode[@"__presets__"] = [NSMutableArray array];
          curr[part] = nextNode;
        }
        curr = curr[part];
      }
      NSMutableArray* plist = curr[@"__presets__"];
      [plist addObject:@{@"title": parts.lastObject, @"path": p}];
    }

    __block void (^populate)(NSMenu*, NSMutableDictionary*);
    void (^populateBlock)(NSMenu*, NSMutableDictionary*) = ^(NSMenu* menu, NSMutableDictionary* node) {
      // 1. Subfolders first, sorted alphabetically
      NSMutableArray<NSString*>* folderKeys = [NSMutableArray arrayWithArray:node.allKeys];
      [folderKeys removeObject:@"__presets__"];
      [folderKeys sortUsingSelector:@selector(localizedCaseInsensitiveCompare:)];

      for (NSString* folderName in folderKeys) {
        NSMenuItem* folderItem = [[NSMenuItem alloc] initWithTitle:folderName action:NULL keyEquivalent:@""];
        NSMenu* subMenu = [[NSMenu alloc] initWithTitle:folderName];
        folderItem.submenu = subMenu;
        [menu addItem:folderItem];
        populate(subMenu, node[folderName]);
      }

      // 2. Presets next, sorted alphabetically
      NSMutableArray<NSDictionary*>* plist = node[@"__presets__"];
      [plist sortUsingComparator:^NSComparisonResult(NSDictionary* a, NSDictionary* b) {
        return [a[@"title"] localizedCaseInsensitiveCompare:b[@"title"]];
      }];
      for (NSDictionary* pinfo in plist) {
        NSString* title = pinfo[@"title"];
        NSString* path = pinfo[@"path"];
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:@""];
        item.target = target;
        item.representedObject = path;
        if ([path isEqualToString:cur]) {
          item.state = NSControlStateValueOn;
        } else {
          item.state = NSControlStateValueOff;
        }
        [menu addItem:item];
      }
    };
    populate = populateBlock;
    populate(targetMenu, root);
    populate = nil;
  }

  void resyncABPresetBSelection() {
    if (!abPresetB) return;
    NSString* cur = abNameB;
    if (!cur.length) cur = @"Default Rig";

    std::function<void(NSMenu*)> updateCheckmarks = [&](NSMenu* menu) {
      for (NSMenuItem* item in menu.itemArray) {
        if (item.hasSubmenu) {
          updateCheckmarks(item.submenu);
        } else if ([item.representedObject isKindOfClass:[NSString class]]) {
          item.state = [item.representedObject isEqualToString:cur] ? NSControlStateValueOn : NSControlStateValueOff;
        }
      }
    };
    updateCheckmarks(abPresetB.menu);

    NSInteger match = -1;
    NSArray<NSMenuItem*>* items = abPresetB.itemArray;
    for (NSInteger i = 0; i < (NSInteger)items.count; ++i) {
      id rep = items[(NSUInteger)i].representedObject;
      if ([rep isKindOfClass:[NSString class]] && [rep isEqualToString:cur]) {
        match = i;
        break;
      }
    }
    if (match >= 0) {
      [abPresetB selectItemAtIndex:match];
    } else {
      [abPresetB selectItem:nil];
      [abPresetB setTitle:cur.lastPathComponent];
    }
  }

  void refreshABMenus() {
    if (!abPresetB || !presetManager) return;
    NSArray<NSString*>* names = presetManager.presetNames ?: @[];
    NSString* cur = presetManager.currentPresetName ?: @"Default Rig";
    NSString* keep = abNameB;
    [abPresetB removeAllItems];
    if (presetManager.isModified) {
      NSString* modTitle = [cur stringByAppendingString:@" *"];
      NSMenuItem* modItem = [[NSMenuItem alloc] initWithTitle:modTitle action:@selector(abPresetChanged:) keyEquivalent:@""];
      modItem.target = (id)uiController;
      modItem.representedObject = abModifiedToken();
      [[abPresetB menu] addItem:modItem];
    }

    if ([names containsObject:@"Default Rig"]) {
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:@"Default Rig" action:@selector(abPresetChanged:) keyEquivalent:@""];
      item.target = (id)uiController;
      item.representedObject = @"Default Rig";
      [[abPresetB menu] addItem:item];
    }

    buildPresetTree(abPresetB.menu, names, (id)uiController, @selector(abPresetChanged:), keep);

    if (presetManager.isModified && !abUserChoseB) {
      keep = abModifiedToken();
    } else if (!keep.length || ([keep isEqualToString:cur] && names.count > 1)) {
      // Default B to something other than the active preset when possible.
      NSString* fallback = nil;
      for (NSString* name in names) {
        if (![name isEqualToString:cur]) { fallback = name; break; }
      }
      if (!fallback.length) fallback = names.firstObject;
      keep = fallback;
    }
    abNameB = keep;
    resyncABPresetBSelection();
    updateABStatus();
  }

  // Snap A to the live active preset (called whenever the main preset
  // selection changes while idle, and after STOP restores A).
  void syncABNameA() {
    if (abCycling) return;
    NSString* cur = presetManager ? presetManager.currentPresetName : nil;
    if (cur.length) abNameA = cur;
    if (presetPopup) resyncPresetPopupSelection();
    updateABStatus();
  }

  void startAB() {
    if (presetManager) {
      if (presetManager.isModified && !abCycling) {
        captureModifiedABState();
      }
      BOOL wasModified = presetManager.isModified;
      [presetManager rescanPresets];
      presetManager.isModified = wasModified;
      refreshABMenus();
      // A is always the live active preset — snapshot it now.
      NSString* cur = presetManager.currentPresetName;
      if (cur.length) abNameA = cur;
    }
    if (!abNameA.length || !abNameB.length) return;
    BOOL sameName = [abNameA isEqualToString:abNameB] ||
        [abNameA.lastPathComponent localizedCaseInsensitiveCompare:abNameB.lastPathComponent] == NSOrderedSame;
    if (sameName && ![abNameB isEqualToString:abModifiedToken()]) {
      NSArray<NSString*>* names = presetManager ? (presetManager.presetNames ?: @[]) : @[];
      NSString* fallback = nil;
      for (NSString* n in names) {
        if (![n isEqualToString:abNameA] &&
            [n.lastPathComponent localizedCaseInsensitiveCompare:abNameA.lastPathComponent] != NSOrderedSame) {
          fallback = n;
          break;
        }
      }
      if (fallback.length) {
        abNameB = fallback;
        resyncABPresetBSelection();
      } else {
        return;  // nothing to compare
      }
    }
    stopABTimer();
    abCycling = true;
    abShowingA = false;  // first tick lands on A immediately
    if (abCycleBtn) {
      abCycleBtn.title = @"STOP";
      abCycleBtn.state = NSControlStateValueOn;
    }
    abTick();  // switch to A right away so START is responsive
    restartABTimer();
    updateABStatus();
  }

  void restartABTimer() {
    stopABTimer();
    const double interval = abIntervalSec < 0.25 ? 0.25 : abIntervalSec;
    abTimer = [NSTimer scheduledTimerWithTimeInterval:interval
                                              target:uiController
                                            selector:@selector(abTimerFired:)
                                            userInfo:nil
                                             repeats:YES];
  }

  __strong id keyEventMonitor = nil;

  void stopKeyEventMonitor() {
    if (keyEventMonitor) {
      [NSEvent removeMonitor:keyEventMonitor];
      keyEventMonitor = nil;
    }
  }

  void installKeyEventMonitor() {
    stopKeyEventMonitor();
    auto alive = this->isAlive;
    RigUIState* selfState = this;
    keyEventMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
        handler:^NSEvent* _Nullable(NSEvent* event) {
      if (!alive || !*alive || !selfState->view || !selfState->uiController) return event;

      NSEventModifierFlags mods = event.modifierFlags &
          (NSEventModifierFlagCommand | NSEventModifierFlagOption |
           NSEventModifierFlagControl | NSEventModifierFlagShift);
      NSString* chars = [event.charactersIgnoringModifiers lowercaseString] ?: @"";

      // Cmd+K: Open AI Tone Tuning
      if (mods == NSEventModifierFlagCommand && [chars isEqualToString:@"k"]) {
        id ctrl = (id)selfState->uiController;
        if (ctrl && [ctrl respondsToSelector:@selector(openAICopilot:)]) {
          [ctrl performSelector:@selector(openAICopilot:) withObject:selfState->aiCopilotBtn];
          return nil;
        }
      }

      // Cmd+A: Select All in active text field or text editor view
      if (mods == NSEventModifierFlagCommand &&
          ([chars isEqualToString:@"a"] || event.keyCode == 0)) {
        NSWindow* targetWin = [NSApp keyWindow] ?: [NSApp modalWindow] ?: selfState->view.window;
        NSResponder* resp = targetWin ? targetWin.firstResponder : nil;
        if ([resp isKindOfClass:[NSText class]]) {
          [(NSText*)resp selectAll:nil];
          return nil;
        }
        if ([resp isKindOfClass:[NSTextField class]]) {
          NSTextField* tf = (NSTextField*)resp;
          [tf selectText:nil];
          if (tf.currentEditor) [tf.currentEditor selectAll:nil];
          return nil;
        }
        if ([resp respondsToSelector:@selector(selectAll:)]) {
          [(id)resp selectAll:nil];
          return nil;
        }
      }

      NSWindow* win = selfState->view.window;
      NSWindow* editorWindow = selfState->transformerPopover.contentViewController.view.window;
      if (!win || selfState->view.isHiddenOrHasHiddenAncestor) return event;
      if (!win.isKeyWindow) {
        if (!editorWindow.isKeyWindow) return event;
        win = editorWindow;
      }
      if ([NSApp modalWindow] != nil) return event;

      // Cmd+S saves the current preset (Cmd+Shift+S opens Save Preset As...)
      if (mods == NSEventModifierFlagCommand &&
          ([chars isEqualToString:@"s"] || event.keyCode == 1)) {
        if ([win.firstResponder isKindOfClass:[NSText class]]) {
          [win makeFirstResponder:nil];
        }
        [(id)selfState->uiController saveCurrentPreset:nil];
        return nil;
      }
      if (mods == (NSEventModifierFlagCommand | NSEventModifierFlagShift) &&
          ([chars isEqualToString:@"s"] || event.keyCode == 1)) {
        if ([win.firstResponder isKindOfClass:[NSText class]]) {
          [win makeFirstResponder:nil];
        }
        [(id)selfState->uiController savePresetAs:nil];
        return nil;
      }

      // Left / Right / Up / Down arrows
      if (mods == 0 && win == selfState->view.window) {
        BOOL isEditingText = [win.firstResponder isKindOfClass:[NSText class]];
        if (!isEditingText) {
          const unsigned short kc = event.keyCode;
          const unichar ch = chars.length > 0 ? [chars characterAtIndex:0] : 0;
          if (selfState->activeTab == 1 && selfState->browserController) {
            // In TONE3000 tab: arrow keys cycle through tone cards!
            // Left (123) or Up (126) -> Previous tone
            if (kc == 123 || kc == 126 || ch == NSLeftArrowFunctionKey || ch == NSUpArrowFunctionKey) {
              [(id<ToneBrowserCycling>)selfState->browserController selectPreviousTone];
              return nil;
            }
            // Right (124) or Down (125) -> Next tone
            if (kc == 124 || kc == 125 || ch == NSRightArrowFunctionKey || ch == NSDownArrowFunctionKey) {
              [(id<ToneBrowserCycling>)selfState->browserController selectNextTone];
              return nil;
            }
          } else {
            // In RIG tab:
            // If a stage card (e.g. Amp Card) is selected, arrow keys cycle its models!
            if (selfState->selectedStageIndex >= 0) {
              id ctrl = (id)selfState->uiController;
              if (kc == 123 || kc == 126 || ch == NSLeftArrowFunctionKey || ch == NSUpArrowFunctionKey) {
                if ([ctrl respondsToSelector:@selector(cyclePreviousStageModel)]) {
                  [ctrl performSelector:@selector(cyclePreviousStageModel)];
                  return nil;
                }
              }
              if (kc == 124 || kc == 125 || ch == NSRightArrowFunctionKey || ch == NSDownArrowFunctionKey) {
                if ([ctrl respondsToSelector:@selector(cycleNextStageModel)]) {
                  [ctrl performSelector:@selector(cycleNextStageModel)];
                  return nil;
                }
              }
            }
            // Otherwise, Left / Right arrows cycle rig presets
            if (kc == 123 || ch == NSLeftArrowFunctionKey) {
              [(id)selfState->uiController prevPresetClicked:nil];
              return nil;
            }
            if (kc == 124 || ch == NSRightArrowFunctionKey) {
              [(id)selfState->uiController nextPresetClicked:nil];
              return nil;
            }
          }
        }
      }
      return event;
    }];
  }

  void stopABTimer() {
    if (abTimer) {
      [abTimer invalidate];
      abTimer = nil;
    }
  }

  void stopAB() {
    stopABTimer();
    abCycling = false;
    if (abCycleBtn) {
      abCycleBtn.title = @"START";
      abCycleBtn.state = NSControlStateValueOff;
    }
    // If modified, restore the modified snapshot so the user's unsaved tweaks
    // remain active; otherwise restore A while preserving any modified snapshot.
    if (presetManager && presetManager.isModified && abModifiedPreset) {
      abApplyCycle(abModifiedToken());
      presetManager.isModified = YES;
    } else if (abNameA.length) {
      BOOL wasModified = presetManager ? presetManager.isModified : NO;
      abApplyCycle(abNameA);
      if (presetManager) presetManager.isModified = wasModified;
    }
    syncABNameA();
    updatePresetDisplayTitle();
  }

  void toggleAB() {
    if (abCycling) stopAB();
    else startAB();
  }

  void rebuildPresetMenu() {
    if (!presetPopup || !presetManager) return;
    [presetPopup removeAllItems];
    NSString* cur = presetManager.currentPresetName ?: @"Default Rig";

    // 1. "Default Rig" always at top if present
    if ([presetManager.presetNames containsObject:@"Default Rig"]) {
      NSMenuItem* defItem = [[NSMenuItem alloc] initWithTitle:@"Default Rig" action:@selector(presetPopupChanged:) keyEquivalent:@""];
      defItem.target = (id)uiController;
      defItem.representedObject = @"Default Rig";
      defItem.state = [cur isEqualToString:@"Default Rig"] ? NSControlStateValueOn : NSControlStateValueOff;
      [[presetPopup menu] addItem:defItem];
    }

    // 2. Build cascading folder tree with subfolders first, then presets
    buildPresetTree(presetPopup.menu, presetManager.presetNames, (id)uiController, @selector(presetPopupChanged:), cur);

    [[presetPopup menu] addItem:[NSMenuItem separatorItem]];

    NSMenuItem* saveItem = [[NSMenuItem alloc] initWithTitle:@"Save Preset"
                                                      action:@selector(saveCurrentPreset:)
                                               keyEquivalent:@""];
    saveItem.target = (id)uiController;
    [[presetPopup menu] addItem:saveItem];

    NSMenuItem* saveAsItem = [[NSMenuItem alloc] initWithTitle:@"Save As…"
                                                        action:@selector(savePresetAs:)
                                                 keyEquivalent:@""];
    saveAsItem.target = (id)uiController;
    [[presetPopup menu] addItem:saveAsItem];

    NSMenuItem* renameItem = [[NSMenuItem alloc] initWithTitle:@"Rename Preset…"
                                                         action:@selector(renameCurrentPreset:)
                                                  keyEquivalent:@""];
    renameItem.target = (id)uiController;
    renameItem.enabled = ![cur isEqualToString:@"Default Rig"] && ![cur.lastPathComponent isEqualToString:@"Default Rig"];
    [[presetPopup menu] addItem:renameItem];

    NSMenuItem* deleteItem = [[NSMenuItem alloc] initWithTitle:@"Delete Preset"
                                                         action:@selector(deleteCurrentPreset:)
                                                  keyEquivalent:@""];
    deleteItem.target = (id)uiController;
    deleteItem.enabled = ![cur isEqualToString:@"Default Rig"] && ![cur.lastPathComponent isEqualToString:@"Default Rig"];
    [[presetPopup menu] addItem:deleteItem];

    NSMenuItem* duplicateItem = [[NSMenuItem alloc] initWithTitle:@"Duplicate Preset"
                                                           action:@selector(duplicateCurrentPreset:)
                                                    keyEquivalent:@""];
    duplicateItem.target = (id)uiController;
    [[presetPopup menu] addItem:duplicateItem];

    [[presetPopup menu] addItem:[NSMenuItem separatorItem]];

    NSMenuItem* resetItem = [[NSMenuItem alloc] initWithTitle:@"Reset to Default"
                                                       action:@selector(resetAllKnobs:)
                                                keyEquivalent:@""];
    resetItem.target = (id)uiController;
    [[presetPopup menu] addItem:resetItem];

    [[presetPopup menu] addItem:[NSMenuItem separatorItem]];

    NSMenuItem* revealItem = [[NSMenuItem alloc] initWithTitle:@"Reveal in Finder"
                                                        action:@selector(revealPresetsInFinder:)
                                                 keyEquivalent:@""];
    revealItem.target = (id)uiController;
    [[presetPopup menu] addItem:revealItem];

    NSMenuItem* organizeItem = [[NSMenuItem alloc] initWithTitle:@"Auto-Organize Presets into Folders"
                                                          action:@selector(autoOrganizePresetsAction:)
                                                   keyEquivalent:@""];
    organizeItem.target = (id)uiController;
    [[presetPopup menu] addItem:organizeItem];

    NSInteger match = -1;
    NSArray<NSMenuItem*>* items = presetPopup.itemArray;
    for (NSInteger i = 0; i < (NSInteger)items.count; ++i) {
      id rep = items[(NSUInteger)i].representedObject;
      if ([rep isKindOfClass:[NSString class]] && [rep isEqualToString:cur]) {
        match = i;
        break;
      }
    }
    if (match >= 0) {
      [presetPopup selectItemAtIndex:match];
    } else {
      [presetPopup selectItem:nil];
      [presetPopup setTitle:cur.lastPathComponent];
    }
    presetPopup.toolTip = [NSString stringWithFormat:@"Active preset: %@\nClick to select a preset, use ←/→ to step up/down through presets, or press ⌘S to save.", cur];
    // Newly saved presets should appear in the A/B slots too.
    refreshABMenus();
  }

  void updatePresetDisplayTitle() {
    auto alive = this->isAlive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!alive || !*alive) return;
      rebuildPresetMenu();
      updateABStatus();
    });
  }

  // Snap the popup back to the current preset without a full menu rebuild.
  // NSPopUpButton keeps whatever row was last picked as its selection — so
  // after a command row (Save / Save As / Delete / Duplicate / Reveal) is
  // chosen and its dialog is cancelled, the button would otherwise keep
  // showing "Delete Preset" etc. Call this synchronously on cancel/failure
  // paths; success paths use updatePresetDisplayTitle() (full rebuild).
  // Must run on the main thread (all preset actions do).
  void resyncPresetPopupSelection() {
    if (!presetPopup || !presetManager) return;
    auto alive = this->isAlive;
    auto resync = ^{
      if (!alive || !*alive) return;
      NSString* cur = presetManager.currentPresetName ?: @"Default Rig";

      std::function<void(NSMenu*)> updateCheckmarks = [&](NSMenu* menu) {
        for (NSMenuItem* item in menu.itemArray) {
          if (item.hasSubmenu) {
            updateCheckmarks(item.submenu);
          } else if ([item.representedObject isKindOfClass:[NSString class]]) {
            item.state = [item.representedObject isEqualToString:cur] ? NSControlStateValueOn : NSControlStateValueOff;
          }
        }
      };
      updateCheckmarks(presetPopup.menu);

      NSInteger match = -1;
      NSArray<NSMenuItem*>* items = presetPopup.itemArray;
      for (NSInteger i = 0; i < (NSInteger)items.count; ++i) {
        id rep = items[(NSUInteger)i].representedObject;
        if ([rep isKindOfClass:[NSString class]] && [rep isEqualToString:cur]) {
          match = i;
          break;
        }
      }
      if (match >= 0) {
        [presetPopup selectItemAtIndex:match];
      } else {
        [presetPopup selectItem:nil];
        [presetPopup setTitle:cur.lastPathComponent];
      }
      presetPopup.toolTip = [NSString stringWithFormat:@"Active preset: %@\nClick to select a preset, use ←/→ to step up/down through presets, or press ⌘S to save.", cur];
    };
    if ([NSThread isMainThread]) {
      resync();
    } else {
      dispatch_async(dispatch_get_main_queue(), resync);
    }
  }

  // Studio Pro Deck per-slot preset dropdowns & user-saved slot presets.
  // Every rack slot in the Studio Pro Deck (and any future pane/slot) registers
  // a descriptor in deckSlotSpecs and renders a preset NSPopUpButton via
  // addSlotPresetDropdown() so users can pick factory presets or create, save,
  // overwrite, and delete their own presets for that specific module.
  __strong NSMutableArray<NSMutableDictionary*>* deckSlotSpecs = nil;
  __strong NSMutableDictionary<NSString*, NSMutableDictionary<NSString*, NSDictionary<NSString*, NSNumber*>*>*>* userSlotPresets = nil;

  static NSString* slotPresetsFilePath() {
    const char* home = std::getenv("HOME");
    NSString* dir = home
        ? [[NSString stringWithUTF8String:home] stringByAppendingPathComponent:@"Library/Application Support/NAM Workstation"]
        : @"./NAM Workstation";
    [[NSFileManager defaultManager] createDirectoryAtPath:dir
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    return [dir stringByAppendingPathComponent:@"slot-presets.json"];
  }

  void ensureSlotPresetStorage() {
    if (!deckSlotSpecs) deckSlotSpecs = [NSMutableArray array];
    if (userSlotPresets) return;
    userSlotPresets = [NSMutableDictionary dictionary];
    NSData* data = [NSData dataWithContentsOfFile:slotPresetsFilePath()];
    if (!data) return;
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![root isKindOfClass:[NSDictionary class]]) return;
    NSDictionary* rootDict = (NSDictionary*)root;
    bool needsSave = false;
    for (id slotKey in rootDict) {
      if (![slotKey isKindOfClass:[NSString class]]) continue;
      id slotVal = rootDict[slotKey];
      if (![slotVal isKindOfClass:[NSDictionary class]]) continue;
      NSMutableDictionary* map = [NSMutableDictionary dictionary];
      for (id presetName in (NSDictionary*)slotVal) {
        if (![presetName isKindOfClass:[NSString class]]) continue;
        id presetVal = ((NSDictionary*)slotVal)[presetName];
        if ([presetVal isKindOfClass:[NSDictionary class]]) {
          NSMutableDictionary* pCopy = [presetVal mutableCopy];
          if ([slotKey isEqualToString:@"sculpt"]) {
            NSArray<NSString*>* odKeys = @[
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveDrivePort],
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveTightPort],
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveVoicingPort],
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveTonePort],
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveLevelPort],
              [NSString stringWithFormat:@"%u", NAMRig::kOverdriveEnabledPort]
            ];
            for (NSString* k in odKeys) {
              if (pCopy[k] != nil) {
                [pCopy removeObjectForKey:k];
                needsSave = true;
              }
            }
          }
          map[presetName] = [pCopy copy];
        }
      }
      userSlotPresets[slotKey] = map;
    }
    if (needsSave) {
      saveUserSlotPresetsToDisk();
    }
  }

  void saveUserSlotPresetsToDisk() {
    ensureSlotPresetStorage();
    NSData* data = [NSJSONSerialization dataWithJSONObject:userSlotPresets
                                                   options:NSJSONWritingPrettyPrinted
                                                     error:nil];
    if (data) {
      [data writeToFile:slotPresetsFilePath() atomically:YES];
    }
  }

  // Cab A/B paths last displayed; Auto speaker profiles resolve from them like the DSP.
  std::string speakerCabPath;
  std::string speakerCabBPath;
  void setSculptPage(bool overdrive) {
    sculptShowsOverdrive = overdrive;
    sculptEqKnobs.hidden = overdrive;
    sculptOdKnobs.hidden = !overdrive;
    for (size_t i = 0; i < sculptPageButtons.size(); ++i)
      sculptPageButtons[i].state = (i == 1) == overdrive ? NSControlStateValueOn : NSControlStateValueOff;
    refreshSculptOverdriveIndicator();
  }

  void refreshSculptOverdriveIndicator() {
    RigButton* od = sculptPageButtons[1];
    if (!od) return;
    const bool on = sculptVisualizer && sculptVisualizer.odDrive >= 0.5f;
    od.title = on ? @"OD \u25CF" : @"OD";
  }

  bool isKnobIndexLit(size_t k) const {
    switch (k) {
      // Stereo Compressor (post-cab)
      case 44: case 45: case 46:
        return postCompressorEnabled >= 0.5f;
      // Stereo Tape Delay
      case 28: case 29: case 30: case 31:
        return rackControls[(size_t)NAMRig::Rack::Delay] >= 0.5f;
      // Studio Plate Reverb
      case 32: case 33: case 34: case 35: case 36:
        return rackControls[(size_t)NAMRig::Rack::Reverb] >= 0.5f;
      // Spatial Acoustics
      case 12: case 13:
        return rackControls[(size_t)NAMRig::Rack::Spatial] >= 0.5f;
      // Dynamic Power Stage
      case 16: case 17: case 18: case 21:
        return rackControls[(size_t)NAMRig::Rack::Power] >= 0.5f;
      // Power Tube Character
      case 37:
        return rackControls[(size_t)NAMRig::Rack::PowerTube] >= 0.5f;
      // Physical Speaker Emulation
      case 22: case 23: case 24: case 25:
        return rackControls[(size_t)NAMRig::Rack::Speaker] >= 0.5f;
      // Dual-Cabinet Blend Console
      case 8: case 9: case 10: case 26: case 27:
        return rackControls[(size_t)NAMRig::Rack::CabConsole] >= 0.5f;
      // Pre-Amp Compressor
      case 3: case 42: case 43:
        return compressorEnabled >= 0.5f;
      // Pre-Amp EQ (Sculpt)
      case 19: case 20: case 38:
        return rackControls[(size_t)NAMRig::Rack::Sculpt] >= 0.5f;
      // Pre-Amp Boost (Overdrive)
      case 39: case 40: case 41: case 47:
        return boostEnabled >= 0.5f;
      // Drop Pitch Shaper
      case 50: case 51:
        return dropPitch != 0;
      // HF Filter (Model Band Limit)
      case 52: case 53:
        return modelBandLimit;
      default:
        return true;
    }
  }

  void updateKnobLitStates() {
    auto applyLit = [](NSSlider* slider, NSTextField* label, bool lit) {
      if (slider && [slider isKindOfClass:[RigKnob class]]) {
        ((RigKnob*)slider).lit = lit ? YES : NO;
      }
      if (label) {
        label.textColor = lit ? rigText() : rigDimText();
      }
    };
    for (size_t k = 0; k < kRigKnobCount; ++k) {
      const bool lit = isKnobIndexLit(k);
      applyLit(knobs[k], valueLabels[k], lit);
      applyLit(deckKnobs[k], deckValueLabels[k], lit);
    }
  }

  void refreshSpeakerVisualizer() {
    if (!speakerVisualizer) return;
    const float rawProfile = currentPortValueForSlot(42);
    const int rawAInt = std::isfinite(rawProfile)
        ? NAMRig::SpeakerDynamics::clampProfile((int)(std::clamp(
              rawProfile, 0.0f, static_cast<float>(NAMRig::SpeakerDynamics::kProfileCount - 1)) + 0.5f))
        : NAMRig::SpeakerDynamics::kCaptured;
    const bool cabAOn = !powerButtons[2] || powerButtons[2].state == NSControlStateValueOn;
    const bool cabBOn = powerButtons[3] && powerButtons[3].state == NSControlStateValueOn;
    int resolvedA = rawAInt;
    if (rawAInt == NAMRig::SpeakerDynamics::kAuto) {
      resolvedA = (!speakerCabPath.empty() || !cabBOn || speakerCabBPath.empty())
          ? NAMRig::SpeakerDynamics::profileFromCabPath(speakerCabPath.c_str())
          : NAMRig::SpeakerDynamics::profileFromCabPath(speakerCabBPath.c_str());
    }
    const float rawProfileB = currentPortValueForSlot(NAMRig::kSpeakerProfileBPort);
    const int rawBInt = std::isfinite(rawProfileB)
        ? NAMRig::SpeakerDynamics::clampProfileB((int)(std::clamp(
              rawProfileB, 0.0f, static_cast<float>(NAMRig::SpeakerDynamics::kProfileBCount - 1)) + 0.5f))
        : NAMRig::SpeakerDynamics::kMatchCabA;
    int resolvedB = resolvedA;
    if (rawBInt == NAMRig::SpeakerDynamics::kMatchCabA) {
      if (rawAInt == NAMRig::SpeakerDynamics::kAuto && !speakerCabBPath.empty()) {
        resolvedB = NAMRig::SpeakerDynamics::profileFromCabPath(speakerCabBPath.c_str());
      }
    } else if (rawBInt == NAMRig::SpeakerDynamics::kAuto) {
      resolvedB = NAMRig::SpeakerDynamics::profileFromCabPath(speakerCabBPath.c_str());
    } else {
      resolvedB = rawBInt;
    }
    const bool cabBLoaded = !speakerCabBPath.empty();
    const bool cabAActive = cabAOn && (!speakerCabPath.empty() || !cabBOn || !cabBLoaded);
    const int primaryProfile = (!cabAOn && cabBOn) ? resolvedB
        : (cabAOn && cabBOn && cabBLoaded && speakerCabPath.empty() &&
           rawAInt == NAMRig::SpeakerDynamics::kAuto &&
           rawBInt == NAMRig::SpeakerDynamics::kMatchCabA)
            ? resolvedB
            : resolvedA;
    speakerVisualizer.cabAActive = cabAActive;
    speakerVisualizer.cabBActive = cabBOn;
    speakerVisualizer.profile = primaryProfile;
    speakerVisualizer.profileB = resolvedB;
    const bool powerOn = rackControls[(size_t)NAMRig::Rack::Power] >= 0.5f;
    const float rawNfb = currentPortValueForSlot(38);
    speakerVisualizer.damping = (powerOn && std::isfinite(rawNfb)) ? rawNfb * 0.01f : 0.0f;
  }

  float currentPortValueForSlot(uint32_t port) const {
    if (port >= NAMRig::kToneEqModePort &&
        port < NAMRig::kToneEqModePort + NAMRig::kToneEqControlCount)
      return toneEqControls[port - NAMRig::kToneEqModePort];
    if (port == NAMRig::kDropPitchPort) return (float)dropPitch;
    if (port == NAMRig::kModelBandLimitPort) return modelBandLimit ? 1.0f : 0.0f;
    if (port == NAMRig::kModelBandLimitSlopePort) return (float)modelBandLimitSlope;
    if (port == NAMRig::kPedalOrderPort) return pedalOrder;
    if (port == NAMRig::kPedal2EnabledPort || port == NAMRig::kPedal3EnabledPort)
      return extraPedalEnabled[port - NAMRig::kPedal2EnabledPort];
    if (NAMRig::isPinEqPort(port)) return pinEqControls[port - NAMRig::kPinEqFirstPort];
    if (port == NAMRig::kPowerTubeTypePort) return (float)powerTubeProfile;
    if (port == NAMRig::kPowerTubeCharacterPort) return powerTubeCharacter;
    if (port == NAMRig::kCompressorEnabledPort) return compressorEnabled ? 1.0f : 0.0f;
    if (port == NAMRig::kOverdriveEnabledPort) return boostEnabled ? 1.0f : 0.0f;
    if (port == NAMRig::kOverdriveVoicingPort) return (float)boostVoicing;
    if (port == NAMRig::kPostCompressorEnabledPort) return postCompressorEnabled;
    if (port >= NAMRig::kRackControlFirstPort &&
        port < NAMRig::kRackControlFirstPort + NAMRig::kRackCount) {
      return rackControls[port - NAMRig::kRackControlFirstPort];
    }
    if (port == 30) {
      return (float)transformerProfile;
    }
    if (port >= NAMRig::kTransformerControlFirstPort &&
        port < NAMRig::kTransformerControlFirstPort + NAMRig::kTransformerControlCount) {
      return transformerAdjustments[port - NAMRig::kTransformerControlFirstPort];
    }
    if (port == 42) {
      NSPopUpButton* p = deckSpeakerProfilePopup ?: speakerProfilePopup;
      return p ? (float)p.indexOfSelectedItem : 0.0f;
    }
    if (port == NAMRig::kSpeakerProfileBPort) {
      return deckSpeakerBProfilePopup ? (float)deckSpeakerBProfilePopup.indexOfSelectedItem
                                      : (float)speakerBProfile;
    }
    if (port == NAMRig::kCabLowCutSlopePort) {
      return cabLowCutSlopePopup ? (float)cabLowCutSlopePopup.indexOfSelectedItem
                                 : (float)cabLowCutSlope;
    }
    if (port == NAMRig::kCabHighCutSlopePort) {
      return cabHighCutSlopePopup ? (float)cabHighCutSlopePopup.indexOfSelectedItem
                                  : (float)cabHighCutSlope;
    }
    if (port == 59) {
      return cab2PolarityInverted ? 1.0f : 0.0f;
    }
    if (port == NAMRig::kSpatialCenterBlendPort) {
      return spatialCenterBlend ? 1.0f : 0.0f;
    }
    if (port == NAMRig::kCabIrAutoTrimPort) {
      return cabIrAutoTrim ? 1.0f : 0.0f;
    }
    for (size_t k = 0; k < kRigKnobCount; ++k) {
      if (kRigKnobPorts[k] == port) {
        NSSlider* knob = knobs[k] ?: deckKnobs[k];
        return knob ? knob.floatValue : kRigKnobDefaults[k];
      }
    }
    return 0.0f;
  }

  NSDictionary<NSString*, NSNumber*>* captureSlotPortValues(NSInteger slotIdx) {
    ensureSlotPresetStorage();
    if (slotIdx < 0 || slotIdx >= (NSInteger)deckSlotSpecs.count) return @{};
    NSDictionary* spec = deckSlotSpecs[(NSUInteger)slotIdx];
    NSArray<NSNumber*>* ports = spec[@"ports"];
    NSMutableDictionary<NSString*, NSNumber*>* out = [NSMutableDictionary dictionaryWithCapacity:ports.count];
    for (NSNumber* pNum in ports) {
      const uint32_t port = pNum.unsignedIntValue;
      out[[pNum stringValue]] = @(currentPortValueForSlot(port));
    }
    return out;
  }

  void rebuildSlotPresetMenu(NSInteger slotIdx) {
    ensureSlotPresetStorage();
    if (slotIdx < 0 || slotIdx >= (NSInteger)deckSlotSpecs.count) return;
    NSMutableDictionary* spec = deckSlotSpecs[(NSUInteger)slotIdx];
    NSPopUpButton* popup = spec[@"popup"];
    if (!popup) return;

    NSString* slotKey = spec[@"key"] ?: @"";
    NSArray<NSString*>* factoryTitles = spec[@"factoryTitles"] ?: @[];
    NSString* selectedTitle = spec[@"selectedTitle"] ?: (factoryTitles.firstObject ?: @"");
    BOOL selectedIsUser = [spec[@"selectedIsUser"] boolValue];

    popup.menu.autoenablesItems = NO;
    [popup removeAllItems];
    NSInteger matchIndex = -1;
    NSInteger itemIdx = 0;

    for (NSUInteger f = 0; f < factoryTitles.count; ++f) {
      NSString* fTitle = factoryTitles[f];
      NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:fTitle action:NULL keyEquivalent:@""];
      item.representedObject = @{
        @"type": @"factory",
        @"slot": @(slotIdx),
        @"index": @((NSInteger)f),
        @"title": fTitle
      };
      [[popup menu] addItem:item];
      if (!selectedIsUser && [fTitle isEqualToString:selectedTitle]) {
        matchIndex = itemIdx;
      }
      ++itemIdx;
    }

    NSDictionary<NSString*, NSDictionary<NSString*, NSNumber*>*>* userMap = userSlotPresets[slotKey];
    if (userMap.count > 0) {
      [[popup menu] addItem:[NSMenuItem separatorItem]];
      ++itemIdx;
      NSArray<NSString*>* sortedNames = [[userMap allKeys] sortedArrayUsingSelector:@selector(localizedCaseInsensitiveCompare:)];
      for (NSString* uName in sortedNames) {
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:uName action:NULL keyEquivalent:@""];
        item.representedObject = @{
          @"type": @"user",
          @"slot": @(slotIdx),
          @"title": uName,
          @"values": userMap[uName] ?: @{}
        };
        [[popup menu] addItem:item];
        if (selectedIsUser && [uName isEqualToString:selectedTitle]) {
          matchIndex = itemIdx;
        }
        ++itemIdx;
      }
    }

    [[popup menu] addItem:[NSMenuItem separatorItem]];

    NSMenuItem* saveItem = [[NSMenuItem alloc] initWithTitle:@"Save Preset"
                                                      action:@selector(saveSlotPreset:)
                                               keyEquivalent:@""];
    saveItem.target = (id)uiController;
    saveItem.tag = slotIdx;
    [[popup menu] addItem:saveItem];

    NSMenuItem* saveAsItem = [[NSMenuItem alloc] initWithTitle:@"Save Preset As…"
                                                        action:@selector(saveSlotPresetAs:)
                                                 keyEquivalent:@""];
    saveAsItem.target = (id)uiController;
    saveAsItem.tag = slotIdx;
    [[popup menu] addItem:saveAsItem];

    NSMenuItem* renameItem = [[NSMenuItem alloc] initWithTitle:@"Rename Preset…"
                                                         action:@selector(renameSlotPreset:)
                                                  keyEquivalent:@""];
    renameItem.target = (id)uiController;
    renameItem.tag = slotIdx;
    renameItem.enabled = selectedIsUser;
    [[popup menu] addItem:renameItem];

    NSMenuItem* deleteItem = [[NSMenuItem alloc] initWithTitle:@"Delete Preset"
                                                        action:@selector(deleteSlotPreset:)
                                                 keyEquivalent:@""];
    deleteItem.target = (id)uiController;
    deleteItem.tag = slotIdx;
    deleteItem.enabled = selectedIsUser;
    [[popup menu] addItem:deleteItem];

    [[popup menu] addItem:[NSMenuItem separatorItem]];

    NSMenuItem* propagateItem = [[NSMenuItem alloc] initWithTitle:@"Propagate to All Saved Presets"
                                                           action:@selector(propagateSlotPresetToAll:)
                                                    keyEquivalent:@""];
    propagateItem.target = (id)uiController;
    propagateItem.tag = slotIdx;
    [[popup menu] addItem:propagateItem];

    if (matchIndex >= 0) {
      [popup selectItemAtIndex:matchIndex];
    } else if (popup.numberOfItems > 0) {
      [popup selectItemAtIndex:0];
      spec[@"selectedTitle"] = factoryTitles.firstObject ?: @"";
      spec[@"selectedIsUser"] = @NO;
    }
  }

  void resyncSlotPresetPopup(NSInteger slotIdx) {
    auto alive = this->isAlive;
    auto resync = ^{
      if (!alive || !*alive) return;
      rebuildSlotPresetMenu(slotIdx);
    };
    if ([NSThread isMainThread]) {
      resync();
    } else {
      dispatch_async(dispatch_get_main_queue(), resync);
    }
  }

  // UI-side persistence: the UI is the single source of truth for the selected
  // model paths (every selection is sent via sendPath). We write them to disk on
  // change and re-send them on every instantiate, so selections survive a
  // plugin-window recreation regardless of the host's LV2-State handling.
  std::array<std::string, 6> selectedPaths{};
  std::array<std::string, 6> selectedImageURLs{};   // thumbnail metadata (persisted)
  std::array<long, 6> selectedToneIds{};            // key into NAM Rig's artwork cache
  // Every model offered by the selected tone/pack.  Hosts such as Element may
  // tear down and recreate an LV2 UI when its window loses focus; keeping only
  // selectedPaths would then rebuild each popup with just its current item.
  std::array<std::vector<std::string>, 6> availableModelPaths{};
  static std::string uiLegacyPersistFile() {
    const char* home = std::getenv("HOME");
    std::string dir = home ? std::string(home) : std::string(".");
    return dir + "/Library/Application Support/NAM Oversampled Rig/rig-model-paths.txt";
  }
  static std::string uiPersistFile() {
    const char* home = std::getenv("HOME");
    std::string dir = home ? std::string(home) : std::string(".");
    dir += "/Library/Application Support/NAM Workstation";
    ::mkdir(dir.c_str(), 0755);
    return dir + "/rig-model-paths.txt";
  }
  void persistSelectedPaths() {
    const std::string file = uiPersistFile();
    std::ofstream out(file, std::ios::trunc);
    if (!out) return;
    for (size_t i = 0; i < selectedPaths.size(); ++i)
      out << selectedPaths[i] << "\n"
          << selectedImageURLs[i] << "\n"
          << selectedToneIds[i] << "\n";
  }
  static std::string uiStageModelsFile(size_t stage) {
    return uiPersistFile() + ".stage-" + std::to_string(stage) + "-models";
  }
  void persistStageModels(size_t stage) {
    if (stage >= availableModelPaths.size()) return;
    std::ofstream out(uiStageModelsFile(stage), std::ios::trunc);
    if (!out) return;
    for (const std::string& path : availableModelPaths[stage])
      if (!path.empty()) out << path << "\n";
  }
  void rememberAvailablePath(size_t stage, const char* path) {
    if (stage >= availableModelPaths.size() || !path || !path[0]) return;
    const std::string copy(path);
    auto& paths = availableModelPaths[stage];
    if (std::find(paths.begin(), paths.end(), copy) != paths.end()) return;
    paths.push_back(copy);
    persistStageModels(stage);
  }
  void restoreStageModels() {
    for (size_t stage = 0; stage < availableModelPaths.size(); ++stage) {
      std::ifstream in(uiStageModelsFile(stage));
      if (!in) {
        const std::string legacy = uiLegacyPersistFile() + ".stage-" +
                                   std::to_string(stage) + "-models";
        in.open(legacy);
      }
      if (!in) continue;  // Backward-compatible with the old selection-only file.
      NSMutableArray<NSString*>* paths = [NSMutableArray array];
      std::string path;
      while (std::getline(in, path)) {
        path.erase(path.find_last_not_of("\r\n") + 1);
        if (!path.empty()) [paths addObject:[NSString stringWithUTF8String:path.c_str()]];
      }
      setStageModels(stage, paths);
    }
  }
  // Re-send any previously selected model paths (and re-apply thumbnails) so the
  // rig comes back after a plugin-window/instance recreation.
  void restoreSelectedPaths() {
    // Restore each popup's complete choice set before selecting/echoing its
    // current path.  This order is important: displayPath must never have to
    // synthesize a one-item popup during UI recreation.
    restoreStageModels();
    const std::string file = uiPersistFile();
    std::ifstream in(file);
    bool migrated = false;
    if (!in) {
      in.open(uiLegacyPersistFile());
      migrated = static_cast<bool>(in);
    }
    if (!in) return;
    for (size_t i = 0; i < selectedPaths.size(); ++i) {
      std::string path, imageURL, toneIdStr;
      if (!std::getline(in, path)) break;
      std::getline(in, imageURL);
      std::getline(in, toneIdStr);
      path.erase(path.find_last_not_of("\r\n") + 1);
      imageURL.erase(imageURL.find_last_not_of("\r\n") + 1);
      toneIdStr.erase(toneIdStr.find_last_not_of("\r\n") + 1);
      long toneId = toneIdStr.empty() ? 0 : std::atol(toneIdStr.c_str());
      selectedPaths[i] = path;
      selectedImageURLs[i] = imageURL;
      selectedToneIds[i] = toneId;
      if (!path.empty()) {
        std::vector<std::string> discovered = discoverModelsForStagePath(path, i);
        if (!discovered.empty()) {
          NSMutableArray<NSString*>* mPaths = [NSMutableArray arrayWithCapacity:discovered.size()];
          for (const auto& m : discovered) {
            if (!m.empty()) [mPaths addObject:[NSString stringWithUTF8String:m.c_str()]];
          }
          setStageModels(i, mPaths);
        }
        sendPath(i, path.c_str());
      } else {
        displayPath(i, "");
      }
      if (imageURL.length() || toneId > 0)
        setStageThumb(i, nil, toneId, imageURL.length() ? [NSString stringWithUTF8String:imageURL.c_str()] : nil);
    }
    if (migrated) persistSelectedPaths();
  }
  void sendPath(size_t stage, const char* path) {
    if (stage >= pathURIDs.size() || !path) return;
    // Remember + persist the selection so it survives a UI/instance recreation.
    rememberAvailablePath(stage, path);
    // A different model never inherits the previous model's artwork metadata;
    // callers that know the new artwork set it again right after this call.
    if (path[0] == '\0' || selectedPaths[stage] != path) { selectedImageURLs[stage].clear(); selectedToneIds[stage] = 0; }
    selectedPaths[stage] = path;
    persistSelectedPaths();
    const size_t length = std::strlen(path) + 1;
    std::vector<uint8_t> buffer(length + 256);
    lv2_atom_forge_set_buffer(&forge, buffer.data(), buffer.size());
    LV2_Atom_Forge_Frame frame{};
    auto* message = reinterpret_cast<LV2_Atom*>(lv2_atom_forge_object(&forge, &frame, 0, patchSet));
    if (!message) return;
    lv2_atom_forge_key(&forge, patchProperty);
    lv2_atom_forge_urid(&forge, pathURIDs[stage]);
    lv2_atom_forge_key(&forge, patchValue);
    lv2_atom_forge_path(&forge, path, static_cast<uint32_t>(length));
    lv2_atom_forge_pop(&forge, &frame);
    write(controller, 0, lv2_atom_total_size(message), eventTransfer, message);
    displayPath(stage, path);
  }
  // Zoom scales the WHOLE UI as one unit with a pure layer transform: rigContent
  // is laid out once at base (1280x520) and pinned there, and we scale its layer
  // by `zoom` anchored top-left. Every child — Auto-Layout tiles, the fixed-frame
  // knobs, dropdowns, tone cards, text, images — renders scaled proportionally,
  // because they all live inside rigContent's layer and are never re-laid out at
  // the zoomed size. `state->view` (the widget Element hosts) and ui_resize are
  // sized to base*zoom so the window matches the scaled content.
  void applyZoom() {
    const CGFloat baseW = 1520.0, baseH = 980.0;
    const CGFloat z = zoom;
    NSView* container = rigContent ? rigContent : view;
    container.layer.anchorPoint = CGPointMake(0, 0);
    container.layer.affineTransform = CGAffineTransformMakeScale(z, z);
    [container setFrame:NSMakeRect(0, 0, baseW, baseH)];   // pin layout at base
    [container setNeedsDisplay:YES];
    [view setFrameSize:NSMakeSize(baseW * z, baseH * z)];
    [view setNeedsLayout:YES];
    if (hostResize && hostResize->ui_resize)
      hostResize->ui_resize(hostResize->handle, baseW * z, baseH * z);
  }

  void sendGet() {
    std::vector<uint8_t> buffer(256);
    lv2_atom_forge_set_buffer(&forge, buffer.data(), buffer.size());
    LV2_Atom_Forge_Frame frame{};
    auto* message = reinterpret_cast<LV2_Atom*>(lv2_atom_forge_object(&forge, &frame, 0, patchGet));
    if (!message) return;
    lv2_atom_forge_pop(&forge, &frame);
    write(controller, 0, lv2_atom_total_size(message), eventTransfer, message);
  }

  void sendControl(uint32_t port, float value) {
    write(controller, port, sizeof(value), 0, &value);
  }

  struct RigModelArchInfo {
    NSString* badgeText;      // e.g. @"A2 · WAVENET", @"A1 · WAVENET", @"CUSTOM · WAVENET", @"CUSTOM · LSTM", @"WAV IR"
    NSString* menuTag;        // e.g. @"[A2 · WaveNet]", @"[A1 · WaveNet]", @"[Custom · WaveNet]", @"[WAV IR]"
    NSString* detailSummary;  // e.g. @"A2 Standard · Slimmable WaveNet (48 kHz)"
    NSString* category;       // @"a2", @"a1", @"custom", @"ir", @"none"
  };

  static RigModelArchInfo inspectModelArch(NSString* path) {
    if (!path.length) {
      return {@"NO MODEL", @"", @"No model loaded", @"none"};
    }
    NSString* ext = path.pathExtension.lowercaseString;
    if ([ext isEqualToString:@"wav"] || [ext isEqualToString:@"wave"] ||
        [ext isEqualToString:@"aif"] || [ext isEqualToString:@"aiff"] ||
        [ext isEqualToString:@"flac"]) {
      return {@"WAV IR", @"[WAV IR]", @"WAV Impulse Response", @"ir"};
    }

    static NSMutableDictionary<NSString*, NSDictionary*>* sArchCache = nil;
    static NSMutableDictionary<NSString*, NSDictionary*>* sManifestCache = nil;
    if (!sArchCache) sArchCache = [NSMutableDictionary dictionary];
    if (!sManifestCache) sManifestCache = [NSMutableDictionary dictionary];

    NSFileManager* fm = [NSFileManager defaultManager];
    BOOL exists = [fm fileExistsAtPath:path];
    unsigned long long fileSize = 0;
    if (exists) {
      NSDictionary* attr = [fm attributesOfItemAtPath:path error:nil];
      fileSize = [attr fileSize];
    }
    NSString* cacheKey = [NSString stringWithFormat:@"%@|%llu", path, fileSize];
    NSDictionary* cached = exists && fileSize > 0 ? sArchCache[cacheKey] : nil;
    if (cached) {
      return {cached[@"badge"], cached[@"menu"], cached[@"detail"], cached[@"cat"]};
    }

    // Check sibling _tone3000.json metadata first (relays architecture_version even before download finishes).
    NSString* t3kArchVer = nil;
    NSString* folder = [path stringByDeletingLastPathComponent];
    NSString* manifestPath = [folder stringByAppendingPathComponent:@"_tone3000.json"];
    if ([fm fileExistsAtPath:manifestPath]) {
      NSDictionary* mAttr = [fm attributesOfItemAtPath:manifestPath error:nil];
      NSString* mKey = [NSString stringWithFormat:@"%@|%llu", manifestPath, [mAttr fileSize]];
      NSDictionary* manifest = sManifestCache[mKey];
      if (!manifest) {
        NSData* mData = [NSData dataWithContentsOfFile:manifestPath];
        if (mData) {
          id obj = [NSJSONSerialization JSONObjectWithData:mData options:0 error:nil];
          if ([obj isKindOfClass:NSDictionary.class]) {
            manifest = obj;
            sManifestCache[mKey] = manifest;
          }
        }
      }
      NSArray* downloads = [manifest[@"downloads"] isKindOfClass:NSArray.class] ? manifest[@"downloads"] : nil;
      NSString* fileBase = path.lastPathComponent;
      NSString* stem = [fileBase stringByDeletingPathExtension];
      for (NSDictionary* dl in downloads) {
        if (![dl isKindOfClass:NSDictionary.class]) continue;
        NSString* localFn = [dl[@"local_filename"] isKindOfClass:NSString.class] ? dl[@"local_filename"] : @"";
        NSDictionary* orig = [dl[@"original_model"] isKindOfClass:NSDictionary.class] ? dl[@"original_model"] : nil;
        NSString* origName = [orig[@"name"] isKindOfClass:NSString.class] ? orig[@"name"] : @"";
        if ([localFn isEqualToString:fileBase] || (origName.length && [stem hasSuffix:origName])) {
          id av = orig[@"architecture_version"];
          if ([av isKindOfClass:NSString.class]) t3kArchVer = [(NSString*)av lowercaseString];
          else if ([av respondsToSelector:@selector(stringValue)]) t3kArchVer = [[av stringValue] lowercaseString];
          break;
        }
      }
    }

    RigModelArchInfo result = {@"NAM MODEL", @"[NAM]", @"NAM Neural Model", @"a2"};
    if ([t3kArchVer isEqualToString:@"2"]) {
      result = {@"A2 · WAVENET", @"[A2 · WaveNet]", @"A2 Standard · WaveNet", @"a2"};
    } else if ([t3kArchVer isEqualToString:@"1"]) {
      result = {@"A1 · WAVENET", @"[A1 · WaveNet]", @"A1 Legacy · WaveNet", @"a1"};
    } else if ([t3kArchVer isEqualToString:@"custom"]) {
      result = {@"CUSTOM · NAM", @"[Custom]", @"Custom Architecture", @"custom"};
    }

    if (exists && fileSize > 0 && fileSize < 25 * 1024 * 1024) {
      NSData* data = [NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:nil];
      NSDictionary* json = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
      if ([json isKindOfClass:NSDictionary.class]) {
        NSString* arch = [json[@"architecture"] isKindOfClass:NSString.class] ? json[@"architecture"] : nil;
        NSString* version = [json[@"version"] isKindOfClass:NSString.class] ? json[@"version"] : @"";
        NSDictionary* config = [json[@"config"] isKindOfClass:NSDictionary.class] ? json[@"config"] : nil;
        int sr = [json[@"sample_rate"] respondsToSelector:@selector(intValue)] ? [json[@"sample_rate"] intValue] : 48000;
        if (sr <= 0) sr = 48000;
        int srKhz = sr / 1000;

        if ([arch isEqualToString:@"SlimmableContainer"]) {
          result = {
            @"A2 · WAVENET",
            @"[A2 · WaveNet]",
            [NSString stringWithFormat:@"A2 Standard · Slimmable WaveNet (3ch/8ch · %d kHz)", srKhz],
            @"a2"
          };
        } else if ([arch isEqualToString:@"WaveNet"]) {
          NSArray* layers = [config[@"layers"] isKindOfClass:NSArray.class] ? config[@"layers"] : @[];
          NSDictionary* l0 = layers.count > 0 && [layers[0] isKindOfClass:NSDictionary.class] ? layers[0] : nil;
          NSDictionary* l1 = layers.count > 1 && [layers[1] isKindOfClass:NSDictionary.class] ? layers[1] : nil;
          int ch0 = [l0[@"channels"] respondsToSelector:@selector(intValue)] ? [l0[@"channels"] intValue] : 0;
          int ch1 = [l1[@"channels"] respondsToSelector:@selector(intValue)] ? [l1[@"channels"] intValue] : 0;
          NSUInteger dil0 = [l0[@"dilations"] isKindOfClass:NSArray.class] ? [l0[@"dilations"] count] : 0;
          bool gated = [l0[@"gated"] boolValue] || [l1[@"gated"] boolValue];

          bool isA2 = [t3kArchVer isEqualToString:@"2"] || (layers.count == 1 && dil0 == 23);
          bool isExplicitCustom = [t3kArchVer isEqualToString:@"custom"];
          bool isA1Official = !isExplicitCustom && layers.count == 2 && !gated && (dil0 == 10 || dil0 == 7) &&
                              ((ch0 == 16 && ch1 == 8) || (ch0 == 12 && ch1 == 6) || (ch0 == 6 && ch1 == 3) ||
                               (ch0 == 8 && ch1 == 4) || (ch0 == 4 && ch1 == 2) || (ch0 == 2 && ch1 == 1));
          if (isA2) {
            if (ch0 == 3) {
              result = {
                @"A2 LITE · WAVENET",
                @"[A2 Lite · WaveNet]",
                [NSString stringWithFormat:@"A2 Lite · WaveNet (1L · 3ch · %d kHz)", srKhz],
                @"a2"
              };
            } else {
              result = {
                @"A2 · WAVENET",
                @"[A2 · WaveNet]",
                [NSString stringWithFormat:@"A2 Standard · WaveNet (1L · %dch · %d kHz)", ch0 > 0 ? ch0 : 8, srKhz],
                @"a2"
              };
            }
          } else if (isA1Official || [t3kArchVer isEqualToString:@"1"]) {
            NSString* sub = @"Standard";
            NSString* badge = @"A1 · WAVENET";
            NSString* tag = @"[A1 · WaveNet]";
            if ((ch0 == 12 && ch1 == 6) || (ch0 == 6 && ch1 == 3)) {
              sub = @"Lite"; badge = @"A1 LITE · WAVENET"; tag = @"[A1 Lite · WaveNet]";
            } else if (ch0 == 8 && ch1 == 4) {
              sub = @"Feather"; badge = @"A1 FEATHER · WAVENET"; tag = @"[A1 Feather · WaveNet]";
            } else if ((ch0 == 4 && ch1 == 2) || (ch0 == 2 && ch1 == 1)) {
              sub = @"Nano"; badge = @"A1 NANO · WAVENET"; tag = @"[A1 Nano · WaveNet]";
            }
            result = {
              badge,
              tag,
              [NSString stringWithFormat:@"A1 %@ · WaveNet (%luL · %d→%dch · %d kHz)",
               sub, (unsigned long)layers.count, ch0, ch1, srKhz],
              @"a1"
            };
          } else {
            NSString* chSummary = ch0 > 0 ? [NSString stringWithFormat:@"%dch", ch0] : @"custom";
            if (layers.count == 2 && ch0 > 0 && ch1 > 0 && ch0 != ch1) {
              chSummary = [NSString stringWithFormat:@"%d→%dch", ch0, ch1];
            }
            result = {
              @"CUSTOM · WAVENET",
              @"[Custom · WaveNet]",
              [NSString stringWithFormat:@"Custom · WaveNet (%luL · %@ · %d kHz)",
               (unsigned long)layers.count, chSummary, srKhz],
              @"custom"
            };
          }
        } else if ([arch isEqualToString:@"LSTM"]) {
          int numLayers = [config[@"num_layers"] respondsToSelector:@selector(intValue)] ? [config[@"num_layers"] intValue] : 0;
          int hiddenSize = [config[@"hidden_size"] respondsToSelector:@selector(intValue)] ? [config[@"hidden_size"] intValue] : 0;
          NSString* badge = (numLayers > 0 && hiddenSize > 0)
              ? [NSString stringWithFormat:@"CUSTOM · LSTM %d×%d", numLayers, hiddenSize]
              : @"CUSTOM · LSTM";
          NSString* tag = (numLayers > 0 && hiddenSize > 0)
              ? [NSString stringWithFormat:@"[Custom · LSTM %d×%d]", numLayers, hiddenSize]
              : @"[Custom · LSTM]";
          result = {
            badge,
            tag,
            [NSString stringWithFormat:@"Custom · LSTM (%d layer%@ × %d hidden · %d kHz)",
             numLayers, numLayers == 1 ? @"" : @"s", hiddenSize, srKhz],
            @"custom"
          };
        } else if ([arch isEqualToString:@"ConvNet"]) {
          result = {@"CUSTOM · CONVNET", @"[Custom · ConvNet]",
                    [NSString stringWithFormat:@"Custom · ConvNet (%d kHz)", srKhz], @"custom"};
        } else if ([arch isEqualToString:@"Linear"]) {
          result = {@"LINEAR · NAM", @"[Linear]",
                    [NSString stringWithFormat:@"Linear NAM Model (%d kHz)", srKhz], @"custom"};
        } else if (arch.length) {
          result = {
            [NSString stringWithFormat:@"CUSTOM · %@", arch.uppercaseString],
            [NSString stringWithFormat:@"[Custom · %@]", arch],
            [NSString stringWithFormat:@"Custom · %@ (%@ · %d kHz)", arch, version.length ? version : @"NAM", srKhz],
            @"custom"
          };
        } else if ([json[@"layers"] isKindOfClass:NSArray.class] && [json[@"layers"] count] > 0) {
          NSDictionary* firstLayer = [json[@"layers"][0] isKindOfClass:NSDictionary.class] ? json[@"layers"][0] : nil;
          NSString* ltype = [firstLayer[@"type"] isKindOfClass:NSString.class] ? [firstLayer[@"type"] uppercaseString] : @"RNN";
          result = {
            [NSString stringWithFormat:@"AIDA-X · %@", ltype],
            [NSString stringWithFormat:@"[AIDA-X · %@]", ltype],
            [NSString stringWithFormat:@"AIDA-X / RTNeural (%@)", ltype],
            @"custom"
          };
        }
        sArchCache[cacheKey] = @{
          @"badge": result.badgeText ?: @"NAM",
          @"menu": result.menuTag ?: @"[NAM]",
          @"detail": result.detailSummary ?: @"NAM Model",
          @"cat": result.category ?: @"a2"
        };
      }
    }
    return result;
  }

  static NSString* cleanModelDisplayName(NSString* path) {
    if (!path.length) return @"—";
    NSString* fn = path.lastPathComponent;
    // Strip legacy "preview_<toneId>_<modelId>_" prefix if present.
    if ([fn hasPrefix:@"preview_"]) {
      NSArray<NSString*>* parts = [fn componentsSeparatedByString:@"_"];
      if (parts.count >= 4) {
        NSRange first = [fn rangeOfString:@"_"];
        NSRange second = [fn rangeOfString:@"_" options:0 range:NSMakeRange(NSMaxRange(first), fn.length - NSMaxRange(first))];
        if (second.location != NSNotFound) {
          NSRange third = [fn rangeOfString:@"_" options:0 range:NSMakeRange(NSMaxRange(second), fn.length - NSMaxRange(second))];
          if (third.location != NSNotFound && NSMaxRange(third) < fn.length) {
            fn = [fn substringFromIndex:NSMaxRange(third)];
          }
        }
      }
    }
    return fn;
  }

  static NSString* formattedModelMenuTitle(NSString* path) {
    if (!path.length) return @"—";
    return cleanModelDisplayName(path);
  }

  static void applyArchBadgeStyle(NSTextField* badge, const RigModelArchInfo& info, NSString* prefix = nil) {
    if (!badge) return;
    if ([info.category isEqualToString:@"none"]) {
      badge.stringValue = prefix.length ? [NSString stringWithFormat:@"%@ · —", prefix] : @"—";
      badge.textColor = rigDimText();
      badge.layer.backgroundColor = [NSColor colorWithSRGBRed:0.14 green:0.15 blue:0.18 alpha:0.78].CGColor;
      badge.layer.borderColor = [NSColor colorWithSRGBRed:0.32 green:0.35 blue:0.42 alpha:0.45].CGColor;
      badge.toolTip = @"No model loaded for this stage.";
      return;
    }
    NSString* label = prefix.length
        ? [NSString stringWithFormat:@"%@: %@", prefix, info.badgeText]
        : info.badgeText;
    badge.stringValue = [NSString stringWithFormat:@"  %@  ", label];
    badge.toolTip = [NSString stringWithFormat:@"Underlying Architecture: %@", info.detailSummary];
    if ([info.category isEqualToString:@"a2"]) {
      badge.textColor = [NSColor colorWithSRGBRed:0.38 green:0.86 blue:1.00 alpha:1.0];
      badge.layer.backgroundColor = [NSColor colorWithSRGBRed:0.06 green:0.20 blue:0.30 alpha:0.90].CGColor;
      badge.layer.borderColor = [NSColor colorWithSRGBRed:0.25 green:0.78 blue:0.98 alpha:0.72].CGColor;
    } else if ([info.category isEqualToString:@"a1"]) {
      badge.textColor = [NSColor colorWithSRGBRed:0.42 green:0.94 blue:0.78 alpha:1.0];
      badge.layer.backgroundColor = [NSColor colorWithSRGBRed:0.06 green:0.23 blue:0.20 alpha:0.90].CGColor;
      badge.layer.borderColor = [NSColor colorWithSRGBRed:0.32 green:0.86 blue:0.70 alpha:0.72].CGColor;
    } else if ([info.category isEqualToString:@"custom"]) {
      badge.textColor = [NSColor colorWithSRGBRed:1.00 green:0.68 blue:0.28 alpha:1.0];
      badge.layer.backgroundColor = [NSColor colorWithSRGBRed:0.28 green:0.16 blue:0.05 alpha:0.92].CGColor;
      badge.layer.borderColor = [NSColor colorWithSRGBRed:1.00 green:0.60 blue:0.20 alpha:0.78].CGColor;
    } else if ([info.category isEqualToString:@"ir"]) {
      badge.textColor = [NSColor colorWithSRGBRed:0.45 green:0.92 blue:0.58 alpha:1.0];
      badge.layer.backgroundColor = [NSColor colorWithSRGBRed:0.07 green:0.23 blue:0.12 alpha:0.90].CGColor;
      badge.layer.borderColor = [NSColor colorWithSRGBRed:0.32 green:0.84 blue:0.48 alpha:0.72].CGColor;
    }
  }

  void updateStageArchBadge(size_t stage, NSString* path) {
    RigModelArchInfo info = inspectModelArch(path);
    if (stage >= 3 && stage < stageArchBadges.size() && stageArchBadges[stage]) {
      applyArchBadgeStyle(stageArchBadges[stage], info, nil);
    }
    if (stage < stageHeaderArchBadges.size() && stageHeaderArchBadges[stage]) {
      applyArchBadgeStyle(stageHeaderArchBadges[stage], info, nil);
    }
  }

  void refreshStageArchitectureUI(size_t stage) {
    if (stage >= modelPickers.size()) return;
    auto alive = this->isAlive;
    auto refresh = ^{
      if (!alive || !*alive) return;
      NSPopUpButton* picker = modelPickers[stage];
      if (!picker) return;
      for (NSMenuItem* item in picker.itemArray) {
        NSString* rep = [item.representedObject isKindOfClass:NSString.class] ? item.representedObject : nil;
        if (rep.length) {
          item.title = formattedModelMenuTitle(rep);
          item.toolTip = modelPickerTooltip(stage, rep);
        }
      }
      NSString* cur = [picker.selectedItem.representedObject isKindOfClass:NSString.class]
          ? picker.selectedItem.representedObject
          : (!selectedPaths[stage].empty() ? [NSString stringWithUTF8String:selectedPaths[stage].c_str()] : nil);
      picker.toolTip = modelPickerTooltip(stage, cur);
      updateStageArchBadge(stage, cur);
    };
    if ([NSThread isMainThread]) refresh();
    else dispatch_async(dispatch_get_main_queue(), refresh);
  }

  static NSString* modelPickerTooltip(size_t stage, NSString* path) {
    NSString* role = (stage == 0 || stage >= 4) ? @"pedal" : (stage == 1 ? @"amp" : @"cabinet");
    NSString* behavior = stage == 2
        ? @"Select the active cabinet NAM model or WAV impulse response."
        : stage == 3
        ? @"Select the second cabinet (Cab B) NAM model or WAV impulse response. It runs parallel to Cab A."
        : [NSString stringWithFormat:@"Select the active %@ NAM model.", role];
    if (!path.length) {
      return [NSString stringWithFormat:@"%@ No model is currently loaded.", behavior];
    }
    RigModelArchInfo info = inspectModelArch(path);
    return [NSString stringWithFormat:@"%@\nArchitecture: %@\nCurrent file: %@",
            behavior, info.detailSummary, path];
  }

  void updatePedalInputVisibility(bool visible) {
    auto alive = this->isAlive;
    auto block = ^{
      if (!alive || !*alive) return;
      if (pedalInputKnobCell) {
        // The workspace exposes input gain on its own Input page, even without a pedal.
        pedalInputKnobCell.hidden = !visible && !workspace;
        if (pedalInputKnobCell.superview) {
          [pedalInputKnobCell.superview layoutSubtreeIfNeeded];
        }
      }
      // Rendering a path (including a host echo or deferred preset refresh)
      // must not write controls or erase the recalled pedal input trim.
    };
    if ([NSThread isMainThread]) block();
    else dispatch_async(dispatch_get_main_queue(), block);
  }

  void displayPath(size_t stage, const char* path) {
    if (stage >= modelPickers.size() || !modelPickers[stage]) return;
    const std::string copy = path ? path : "";
    NSPopUpButton* picker = modelPickers[stage];
    NSMutableArray<NSString*>* savedPaths = [NSMutableArray array];
    for (const std::string& saved : availableModelPaths[stage])
      [savedPaths addObject:[NSString stringWithUTF8String:saved.c_str()]];
    auto alive = isAlive;
    dispatch_async(dispatch_get_main_queue(), ^{
      if ((stage == 2 || stage == 3) && alive && *alive) {
        if (stage == 2) speakerCabPath = copy;
        else speakerCabBPath = copy;
        refreshSpeakerVisualizer();
      }
      if (stage == 0 && alive && *alive) {
        updatePedalInputVisibility(!copy.empty());
      }
      if (copy.empty()) {
        [picker removeAllItems];
        [picker addItemWithTitle:(stage == 3 ? @"No Cab B loaded" : @"No model loaded")];
        picker.itemArray.firstObject.enabled = NO;
        picker.itemArray.firstObject.toolTip = modelPickerTooltip(stage, nil);
        for (NSString* p in savedPaths) {
          NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:formattedModelMenuTitle(p) action:NULL keyEquivalent:@""];
          it.representedObject = p; it.toolTip = modelPickerTooltip(stage, p);
          [[picker menu] addItem:it];
        }
        [picker selectItemAtIndex:0];
        picker.enabled = savedPaths.count == 0 ? NO : YES;
        picker.toolTip = modelPickerTooltip(stage, nil);
        updateStageArchBadge(stage, nil);
        NSMenuItem* libItem = [[RigProfileCatalog sharedCatalog] modelPickerLibraryMenuItemForStage:stage
                                                                                             target:(id)uiController
                                                                                             action:@selector(selectLibraryModelItem:)
                                                                                        currentPath:nil];
        if (libItem) {
          [[picker menu] addItem:[NSMenuItem separatorItem]];
          [[picker menu] addItem:libItem];
          picker.enabled = YES;
        }
        return;
      }
      NSString* full = [NSString stringWithUTF8String:copy.c_str()];
      NSArray<NSMenuItem*>* items = picker.itemArray;
      NSInteger match = -1;
      for (NSInteger i = 0; i < (NSInteger)items.count; ++i) {
        NSString* rep = items[(NSUInteger)i].representedObject;
        if (rep && [rep isEqualToString:full]) {
          items[(NSUInteger)i].title = formattedModelMenuTitle(full);
          items[(NSUInteger)i].toolTip = modelPickerTooltip(stage, full);
          match = i;
          break;
        }
      }
      if (match >= 0) {
        [picker selectItemAtIndex:match];
        picker.enabled = YES;
      } else {
        NSMenuItem* it = [[NSMenuItem alloc] initWithTitle:formattedModelMenuTitle(full) action:NULL keyEquivalent:@""];
        it.representedObject = full; it.toolTip = modelPickerTooltip(stage, full);
        [[picker menu] addItem:it];
        [picker selectItem:it];
        picker.enabled = YES;
      }
      picker.toolTip = modelPickerTooltip(stage, full);
      updateStageArchBadge(stage, full);
    });
  }

  // Placeholder SF Symbol shown when no tone artwork is available for a stage.
  static NSString* placeholderSymbolForStage(size_t stage) {
    return (stage == 0 || stage >= 4) ? @"guitars" : (stage == 2 ? @"speaker.wave.3.fill" : @"bolt.fill");
  }

  // Populate a tile's model selector with the models available for that stage.
  // The dropdown is the tile's model control, so it's always visible once a
  // stage has models; the old filename text label is redundant and removed.
  void setStageModels(size_t stage, NSArray<NSString*>* paths) {
    if (stage >= availableModelPaths.size()) return;
    availableModelPaths[stage].clear();
    for (NSString* p in paths)
      if (p.length) availableModelPaths[stage].push_back(p.UTF8String);
    persistStageModels(stage);
    if (stage >= modelPickers.size()) return;

    auto updatePicker = ^{
      NSPopUpButton* picker = modelPickers[stage];
      if (!picker) return;
      [picker removeAllItems];
      for (NSString* p in paths) {
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:(p.length ? formattedModelMenuTitle(p) : @"—")
                                                      action:NULL keyEquivalent:@""];
        item.representedObject = p;
        item.toolTip = modelPickerTooltip(stage, p);
        [[picker menu] addItem:item];
      }
      if (paths.count == 0) {
        [picker addItemWithTitle:(stage == 3 ? @"No Cab B loaded" : @"No model loaded")];
        picker.itemArray.firstObject.toolTip = modelPickerTooltip(stage, nil);
        picker.enabled = NO;
        picker.toolTip = modelPickerTooltip(stage, nil);
        updateStageArchBadge(stage, nil);
      } else {
        picker.enabled = YES;
        NSInteger selected = 0;
        if (!selectedPaths[stage].empty()) {
          NSString* current = [NSString stringWithUTF8String:selectedPaths[stage].c_str()];
          for (NSInteger i = 0; i < (NSInteger)picker.itemArray.count; ++i)
            if ([picker.itemArray[(NSUInteger)i].representedObject isEqualToString:current]) {
              selected = i; break;
            }
        }
        [picker selectItemAtIndex:selected];
        NSString* activePath = picker.selectedItem.representedObject;
        picker.toolTip = modelPickerTooltip(stage, activePath);
        updateStageArchBadge(stage, activePath);
      }
      NSString* curPath = !selectedPaths[stage].empty()
          ? [NSString stringWithUTF8String:selectedPaths[stage].c_str()] : nil;
      NSMenuItem* libItem = [[RigProfileCatalog sharedCatalog] modelPickerLibraryMenuItemForStage:stage
                                                                                           target:(id)uiController
                                                                                           action:@selector(selectLibraryModelItem:)
                                                                                      currentPath:curPath];
      if (libItem) {
        [[picker menu] addItem:[NSMenuItem separatorItem]];
        [[picker menu] addItem:libItem];
        if (paths.count == 0) picker.enabled = YES;
      }
      picker.hidden = NO;
    };

    if ([NSThread isMainThread]) {
      updatePicker();
    } else {
      dispatch_async(dispatch_get_main_queue(), updatePicker);
    }
  }

  // Sets the gear thumbnail for a stage. Resolution order:
  //   1. `artworkPath` (NAM Rig's cached PNG) if it exists,
  //   2. NAM Rig's Tone3000 State Artwork cache for stage+toneId,
  //   3. the tone's online `imageURL` (downloaded async),
  //   4. a generic placeholder SF Symbol.
  // A placeholder is shown immediately; the real image swaps in when available.
  void clearStageThumbMetadata(size_t stage) {
    if (stage >= selectedImageURLs.size()) return;
    if (selectedImageURLs[stage].empty() && selectedToneIds[stage] == 0) return;
    selectedImageURLs[stage].clear();
    selectedToneIds[stage] = 0;
    persistSelectedPaths();
  }

  void setStageThumb(size_t stage, NSString* artworkPath, NSInteger toneId, NSString* imageURL) {
    if (stage >= stageImages.size() || !stageImages[stage]) return;
    const size_t s = stage;
    const uint64_t generation = ++stageThumbGeneration[s];

    // Persist thumbnail metadata so it survives an instance recreation. Only do
    // this when real artwork data is present — placeholder calls (all nil/0),
    // e.g. during initial tile setup, must not clobber the persisted selection.
    if (toneId > 0 || imageURL.length || artworkPath.length) {
      selectedImageURLs[s] = imageURL.length ? imageURL.UTF8String : std::string();
      selectedToneIds[s] = (long)toneId;
      persistSelectedPaths();
    }

    // Fallback placeholder first so the well is never empty.
    dispatch_async(dispatch_get_main_queue(), ^{
      if (stageThumbGeneration[s] != generation) return;
      NSImage* icon = [NSImage imageWithSystemSymbolName:placeholderSymbolForStage(s)
                                  accessibilityDescription:nil];
      icon = [icon imageWithSymbolConfiguration:
              [NSImageSymbolConfiguration configurationWithPointSize:56 weight:NSFontWeightLight]];
      stageImages[s].image = icon;
      stageImages[s].contentTintColor = [NSColor colorWithSRGBRed:0.58 green:0.60 blue:0.65 alpha:0.65];
      stageImages[s].imageScaling = NSImageScaleProportionallyDown;
    });

    NSImage* image = nil;
    if (artworkPath.length && [[NSFileManager defaultManager] fileExistsAtPath:artworkPath])
      image = [[NSImage alloc] initWithContentsOfFile:artworkPath];
    if (!image && toneId > 0) {
      NSString* prefix = (s == 0 || s >= 4) ? @"pedal" : (s == 2 ? @"cab" : @"amp");
      NSString* cache = [@"~/Library/Caches/NAM Rig/NAM Rig/Tone3000 State Artwork"
                         stringByExpandingTildeInPath];
      NSString* candidate = [[cache stringByAppendingPathComponent:
                              [NSString stringWithFormat:@"%@-%ld.png", prefix, (long)toneId]] stringByRemovingPercentEncoding];
      if ([[NSFileManager defaultManager] fileExistsAtPath:candidate])
        image = [[NSImage alloc] initWithContentsOfFile:candidate];
    }

    if (image) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (stageThumbGeneration[s] != generation) return;
        stageImages[s].imageScaling = NSImageScaleProportionallyUpOrDown;
        stageImages[s].image = image;
      });
      return;
    }

    // Last resort: fetch the tone's online artwork.
    if (imageURL.length) {
      NSURL* url = [NSURL URLWithString:imageURL];
      // __weak (zeroing): if the UI is torn down before the download lands,
      // iv becomes nil and the guard below actually works. __unsafe_unretained
      // would leave a dangling non-nil pointer -> use-after-free on close.
      __weak NSImageView* iv = stageImages[s];
      [[[NSURLSession sharedSession] dataTaskWithURL:url
                                   completionHandler:^(NSData* data, NSURLResponse*, NSError*) {
        if (!data.length) return;
        NSImage* downloaded = [[NSImage alloc] initWithData:data];
        if (!downloaded || downloaded.size.width <= 0 || downloaded.size.height <= 0) return;
        dispatch_async(dispatch_get_main_queue(), ^{
          if (!iv || stageThumbGeneration[s] != generation) return;
          iv.imageScaling = NSImageScaleProportionallyUpOrDown;
          iv.image = downloaded;
        });
      }] resume];
    }
  }

  // Automatically resolves and applies the gear thumbnail for a stage from its model path.
  void updateThumbnailForStagePath(size_t stage, NSString* modelPath) {
    if (stage >= stageImages.size()) return;
    if (!modelPath.length) {
      clearStageThumbMetadata(stage);
      setStageThumb(stage, nil, 0, nil);
      return;
    }

    NSString* folder = [modelPath stringByDeletingLastPathComponent];
    NSFileManager* fm = [NSFileManager defaultManager];

    // 1. Check if folder has a Tone3000 manifest
    NSString* manifestPath = [folder stringByAppendingPathComponent:@"_tone3000.json"];
    if ([fm fileExistsAtPath:manifestPath]) {
      NSData* data = [NSData dataWithContentsOfFile:manifestPath];
      if (data) {
        NSDictionary* root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
        NSDictionary* toneDict = [root[@"tone"] isKindOfClass:[NSDictionary class]] ? root[@"tone"] : nil;
        if (toneDict) {
          NSInteger toneId = [toneDict[@"id"] respondsToSelector:@selector(integerValue)] ? [toneDict[@"id"] integerValue] : 0;
          NSArray* images = [toneDict[@"images"] isKindOfClass:[NSArray class]] ? toneDict[@"images"] : nil;
          NSString* imgURL = (images.count > 0 && [images[0] isKindOfClass:[NSString class]]) ? images[0] : nil;

          NSString* prefix = (stage == 0 || stage >= 4) ? @"pedal" : (stage == 2 || stage == 3 ? @"cab" : @"amp");
          NSString* cacheDir = [@"~/Library/Caches/NAM Rig/NAM Rig/Tone3000 State Artwork" stringByExpandingTildeInPath];
          NSString* cachedArtwork = [cacheDir stringByAppendingPathComponent:[NSString stringWithFormat:@"%@-%ld.png", prefix, (long)toneId]];
          NSString* artworkPath = [fm fileExistsAtPath:cachedArtwork] ? cachedArtwork : nil;

          setStageThumb(stage, artworkPath, toneId, imgURL);
          return;
        }
      }
    }

    // 2. Check local sibling images in the same folder
    NSString* baseWithoutExt = [modelPath stringByDeletingPathExtension];
    NSArray<NSString*>* imageExtensions = @[@"png", @"jpg", @"jpeg", @"webp"];
    for (NSString* ext in imageExtensions) {
      NSString* directImg = [baseWithoutExt stringByAppendingPathExtension:ext];
      if ([fm fileExistsAtPath:directImg]) {
        setStageThumb(stage, directImg, 0, nil);
        return;
      }
    }

    NSArray<NSString*>* genericNames = @[@"artwork", @"image", @"cover", @"thumb", @"thumbnail"];
    for (NSString* gen in genericNames) {
      for (NSString* ext in imageExtensions) {
        NSString* genPath = [folder stringByAppendingPathComponent:[gen stringByAppendingPathExtension:ext]];
        if ([fm fileExistsAtPath:genPath]) {
          setStageThumb(stage, genPath, 0, nil);
          return;
        }
      }
    }

    // 3. Fallback: Revert to clean placeholder icon so stale/unrelated amp artwork is cleared
    clearStageThumbMetadata(stage);
    setStageThumb(stage, nil, 0, nil);
  }

  void cancelTransformerEditing() {
    for (size_t i = 0; i < transformerSpecLabels.size(); ++i) {
      if (!transformerSpecEditing[i]) continue;
      transformerSpecEditing[i] = false;
      [transformerSpecLabels[i] abortEditing];
      [transformerSpecLabels[i].window makeFirstResponder:nil];
    }
    const auto values = NAMRig::OutputTransformer::controlValues(
        NAMRig::OutputTransformer::parametersForProfile(transformerProfile, transformerAdjustments));
    for (size_t i = 0; i < values.size(); ++i) {
      if (!transformerFieldEditing[i]) continue;
      transformerFieldEditing[i] = false;
      NSTextField* field = transformerFields[i];
      field.stringValue = transformerValueText(i, values[i]);
      [field abortEditing];
      [field.window makeFirstResponder:nil];
    }
  }

  static NSString* transformerValueText(size_t index, float value) {
    if (index == 6 || index == 9)
      return [NSString stringWithFormat:@"%+.2f dB", value];
    if (index == 3) return [NSString stringWithFormat:@"%.1f%%", value];
    if (index == 2) return [NSString stringWithFormat:@"%.2fx", value];
    if (index == 7 || index == 10) return [NSString stringWithFormat:@"%.2f", value];
    return [NSString stringWithFormat:@"%.0f Hz", value];
  }

  std::array<float, 2> transformerControlRange(size_t index) const {
    static constexpr float mins[] = {5, 2000, 0.5f, 0, 20, 100, -12, 0.2f, 100, -12, 0.2f};
    static constexpr float maxes[] = {300, 24000, 10, 100, 400, 12000, 12, 4, 12000, 12, 4};
    const auto base = NAMRig::OutputTransformer::controlValues(
        NAMRig::OutputTransformer::parametersForProfile(transformerProfile));
    const auto& c = NAMRig::kTransformerControls[index];
    const bool ratio = c.defaultValue == 1.0f;
    return {std::max(mins[index], ratio ? base[index] * c.minimum : base[index] + c.minimum),
            std::min(maxes[index], ratio ? base[index] * c.maximum : base[index] + c.maximum)};
  }

  NSArray<NSString*>* transformerSpecTexts() const {
    const auto p = NAMRig::OutputTransformer::parametersForProfile(transformerProfile, transformerAdjustments);
    return transformerProfile == 0
        ? @[@"Linear (Captured)", @"0% (Transparent)", @"Flat (0.0 dB)", @"None (0.0 dB)"]
        : @[[NSString stringWithFormat:@"%.0f Hz - %.1f kHz", p.lowCutHz, p.highCutHz / 1000.0],
            [NSString stringWithFormat:@"%.2fx / %.0f%% Mix", p.drive, p.saturationMix * 100.0],
            [NSString stringWithFormat:@"%+.1f dB @ %.2f kHz", p.voiceDb, p.voiceHz / 1000.0],
            [NSString stringWithFormat:@"%+.1f dB @ %.2f kHz", p.leakageDb, p.leakageHz / 1000.0]];
  }

  void updateTransformerTelemetry(int idx) {
    idx = NAMRig::OutputTransformer::clampProfile(idx);
    const auto p = NAMRig::OutputTransformer::parametersForProfile(idx, transformerAdjustments);
    if (transformerVisualizer) {
      transformerVisualizer.profile = idx;
      transformerVisualizer.parameters = p;
    }
    NSArray<NSString*>* vals = transformerSpecTexts();
    for (size_t i = 0; i < 4; ++i) {
      if (transformerSpecLabels[i]) {
        transformerSpecLabels[i].enabled = idx != 0;
        if (!transformerSpecEditing[i]) transformerSpecLabels[i].stringValue = vals[i];
      }
    }
    const auto values = NAMRig::OutputTransformer::controlValues(p);
    for (size_t i = 0; i < values.size(); ++i) {
      NSSlider* slider = transformerSliders[i];
      if (slider) {
        const auto range = transformerControlRange(i);
        const bool log = NAMRig::kTransformerControls[i].logarithmic;
        slider.minValue = log ? std::log(range[0]) : range[0];
        slider.maxValue = log ? std::log(range[1]) : range[1];
        slider.doubleValue = log ? std::log(values[i]) : values[i];
        slider.enabled = idx != 0;
      }
      if (transformerFields[i]) {
        transformerFields[i].enabled = idx != 0;
        if (!transformerFieldEditing[i])
          transformerFields[i].stringValue = transformerValueText(i, values[i]);
      }
    }
  }

  int pedalOrder = 0;
  std::array<float, 2> extraPedalEnabled{};
  void updateControl(uint32_t port, float value) {
    if (port >= 12 && port <= 14)
      value = std::isfinite(value) ? std::clamp(value, -12.0f, 12.0f) : 0.0f;
    if (((port >= 12 && port <= 14) ||
         (port >= NAMRig::kToneEqModePort &&
          port < NAMRig::kToneEqModePort + NAMRig::kToneEqControlCount)) &&
        ![NSThread isMainThread]) {
      auto alive = isAlive;
      dispatch_async(dispatch_get_main_queue(), ^{ if (alive && *alive) updateControl(port, value); });
      return;
    }
    if (port == NAMRig::kOutputReductionPort) {
      const float db = std::isfinite(value) ? std::clamp(value, 0.0f, 240.0f) : 0.0f;
      auto alive = isAlive;
      auto refresh = ^{
        if (!alive || !*alive) return;
        if (outputReductionMeter) outputReductionMeter.doubleValue = db;
        if (outputReductionLabel) outputReductionLabel.stringValue = [NSString stringWithFormat:@"%.1f dB", db];
      };
      if ([NSThread isMainThread]) refresh(); else dispatch_async(dispatch_get_main_queue(), refresh);
      return;
    }
    if (port >= NAMRig::kPedal2EnabledPort && port <= NAMRig::kPedalOrderPort) {
      if (port == NAMRig::kPedalOrderPort)
        pedalOrder = std::isfinite(value) ? (int)(std::clamp(value, 0.0f, 5.0f) + 0.5f) : 0;
      else extraPedalEnabled[port - NAMRig::kPedal2EnabledPort] = std::isfinite(value) && value >= 0.5f ? 1 : 0;
      auto alive = isAlive;
      auto refresh = ^{ if (alive && *alive) [workspace refreshPedalBoard]; };
      if ([NSThread isMainThread]) refresh(); else dispatch_async(dispatch_get_main_queue(), refresh);
      return;
    }
    auto alive = this->isAlive;
    if (port == NAMRig::kPostCompressorEnabledPort) {
      postCompressorEnabled = std::isfinite(value) ? (value >= 0.5f ? 1.0f : 0.0f) : 1.0f;
      auto updatePostComp = ^{
        if (!alive || !*alive) return;
        const bool enabled = postCompressorEnabled >= 0.5f;
        if (postCompressorVisualizer) {
          postCompressorVisualizer.enabled = enabled;
          postCompressorVisualizer.needsDisplay = YES;
        }
        if (postCompressorButton) {
          postCompressorButton.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
          postCompressorButton.title = enabled ? @"ON" : @"OFF";
          postCompressorButton.primary = enabled;
          postCompressorButton.needsDisplay = YES;
        }
        updateKnobLitStates();
      };
      if ([NSThread isMainThread]) updatePostComp();
      else dispatch_async(dispatch_get_main_queue(), updatePostComp);
      return;
    }
    if (port >= NAMRig::kRackControlFirstPort &&
        port < NAMRig::kRackControlFirstPort + NAMRig::kRackCount) {
      const size_t index = port - NAMRig::kRackControlFirstPort;
      // Keep logical state current before preset and A/B snapshots are captured.
      rackControls[index] = std::isfinite(value)
          ? (value >= 0.5f ? 1.0f : 0.0f) : NAMRig::kRackControlDefaults[index];
      auto updateRack = ^{
        if (!alive || !*alive) return;
        if (index == (size_t)NAMRig::Rack::PowerTube && powerTubeVisualizer)
          powerTubeVisualizer.enabled = rackControls[index] >= 0.5f;
        if (index == (size_t)NAMRig::Rack::Sculpt && sculptVisualizer) {
          sculptVisualizer.enabled = rackControls[index] >= 0.5f;
          sculptVisualizer.needsDisplay = YES;
        }
        if (index == (size_t)NAMRig::Rack::Power) refreshSpeakerVisualizer();
        updateKnobLitStates();
        RigButton* button = rackButtons[index];
        if (!button) return;
        const bool enabled = rackControls[index] >= 0.5f;
        button.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
        button.title = enabled ? @"ON" : @"OFF";
        button.primary = enabled;
        button.needsDisplay = YES;
      };
      if ([NSThread isMainThread]) updateRack();
      else dispatch_async(dispatch_get_main_queue(), updateRack);
      return;
    }
    if (port == NAMRig::kCompressorEnabledPort) {
      compressorEnabled = std::isfinite(value) ? (value >= 0.5f ? 1.0f : 0.0f) : 1.0f;
      auto updateComp = ^{
        if (!alive || !*alive) return;
        if (compressorVisualizer) {
          compressorVisualizer.enabled = compressorEnabled >= 0.5f;
          compressorVisualizer.needsDisplay = YES;
        }
        if (compressorButton) {
          const bool enabled = compressorEnabled >= 0.5f;
          compressorButton.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
          compressorButton.title = enabled ? @"ON" : @"OFF";
          compressorButton.primary = enabled;
          compressorButton.needsDisplay = YES;
        }
        updateKnobLitStates();
      };
      if ([NSThread isMainThread]) updateComp();
      else dispatch_async(dispatch_get_main_queue(), updateComp);
      return;
    }
    if (port == NAMRig::kOverdriveEnabledPort) {
      boostEnabled = std::isfinite(value) ? (value >= 0.5f ? 1.0f : 0.0f) : 1.0f;
      auto updateBoost = ^{
        if (!alive || !*alive) return;
        if (boostVisualizer) {
          boostVisualizer.enabled = boostEnabled >= 0.5f;
          boostVisualizer.needsDisplay = YES;
        }
        if (boostButton) {
          const bool enabled = boostEnabled >= 0.5f;
          boostButton.state = enabled ? NSControlStateValueOn : NSControlStateValueOff;
          boostButton.title = enabled ? @"ON" : @"OFF";
          boostButton.primary = enabled;
          boostButton.needsDisplay = YES;
        }
        updateKnobLitStates();
      };
      if ([NSThread isMainThread]) updateBoost();
      else dispatch_async(dispatch_get_main_queue(), updateBoost);
      return;
    }
    if (port == NAMRig::kOverdriveVoicingPort) {
      const int v = std::isfinite(value)
          ? std::clamp((int)(value + 0.5f), 0, (int)NAMRig::kOverdriveVoicingMax) : 0;
      auto updateVoicing = ^{
        if (!alive || !*alive) return;
        boostVoicing = v;
        if (boostVoicingPopup) {
          [boostVoicingPopup selectItemAtIndex:v];
          boostVoicingPopup.toolTip = boostVoicingPopup.selectedItem.toolTip;
        }
        if (boostVisualizer) {
          boostVisualizer.voicing = v;
          boostVisualizer.needsDisplay = YES;
        }
      };
      if ([NSThread isMainThread]) updateVoicing();
      else dispatch_async(dispatch_get_main_queue(), updateVoicing);
      return;
    }
    if (port == NAMRig::kPowerTubeTypePort) {
      const int profile = std::isfinite(value) ? NAMRig::PowerTube::clampProfile(
          (int)(std::clamp(value, 0.0f, (float)NAMRig::PowerTube::kProfileCount - 1) + 0.5f))
          : NAMRig::PowerTube::kCaptured;
      auto updateTube = ^{
        if (!alive || !*alive) return;
        powerTubeProfile = profile;
        if (powerTubePopup) {
          [powerTubePopup selectItemAtIndex:profile];
          powerTubePopup.toolTip = powerTubePopup.selectedItem.toolTip;
        }
        if (powerTubeVisualizer) powerTubeVisualizer.profile = profile;
      };
      if ([NSThread isMainThread]) updateTube();
      else dispatch_async(dispatch_get_main_queue(), updateTube);
      return;
    }
    if (port == NAMRig::kModelBandLimitPort) {
      const bool on = value >= 0.5f;
      auto updateBandLimit = ^{
        if (!alive || !*alive) return;
        modelBandLimit = on;
        for (NSButton* button in modelBandLimitButtons)
          button.state = on ? NSControlStateValueOn : NSControlStateValueOff;
        for (NSView* v in modelBandLimitDetailViews)
          v.alphaValue = on ? 1.0f : 0.55f;
        for (NSTextField* lbl in modelBandLimitStatusLabels) {
          lbl.stringValue = on ? @"ACTIVE" : @"BYPASSED";
          lbl.textColor = on ? [NSColor colorWithSRGBRed:0.30 green:0.90 blue:0.60 alpha:1.0]
                             : [NSColor colorWithWhite:0.55 alpha:1.0];
        }
        updateKnobLitStates();
      };
      if ([NSThread isMainThread]) updateBandLimit();
      else dispatch_async(dispatch_get_main_queue(), updateBandLimit);
      return;
    }
    if (port == NAMRig::kModelBandLimitSlopePort) {
      const int slope = NAMRig::ModelBandLimit::clampSlope(value);
      auto updateSlope = ^{
        if (!alive || !*alive) return;
        modelBandLimitSlope = slope;
        for (NSPopUpButton* popup in modelBandLimitSlopePopups)
          [popup selectItemWithTag:slope];
      };
      if ([NSThread isMainThread]) updateSlope();
      else dispatch_async(dispatch_get_main_queue(), updateSlope);
      return;
    }
    if (port == NAMRig::kDropPitchPort) {
      const int st = NAMRig::clampDropPitch(value);
      auto updateDrop = ^{
        if (!alive || !*alive) return;
        dropPitch = st;
        for (NSPopUpButton* popup in dropPitchPopups) [popup selectItemWithTag:st];
        updateKnobLitStates();
      };
      if ([NSThread isMainThread]) updateDrop();
      else dispatch_async(dispatch_get_main_queue(), updateDrop);
      return;
    }
    if (port >= NAMRig::kToneEqModePort &&
        port < NAMRig::kToneEqModePort + NAMRig::kToneEqControlCount) {
      const float toneValue = NAMRig::clampToneEqValue(port, value);
      const bool changed = toneEqControls[port - NAMRig::kToneEqModePort] != toneValue;
      toneEqControls[port - NAMRig::kToneEqModePort] = toneValue;
      auto updateTone = ^{
        if (!alive || !*alive) return;
        if (port != NAMRig::kToneEqModePort &&
            (port - NAMRig::kToneEqFirstPort) % NAMRig::kPinEqBandParams == NAMRig::kPinGain) {
          const size_t band = (port - NAMRig::kToneEqFirstPort) / NAMRig::kPinEqBandParams;
          toneEqLevers[band].floatValue = toneValue;
          toneEqLeverValues[band].stringValue = [NSString stringWithFormat:@"%+.1f", toneValue];
          if (changed) synchronizeToneEq(true);
        }
      };
      if ([NSThread isMainThread]) updateTone();
      else dispatch_async(dispatch_get_main_queue(), updateTone);
      return;
    }
    if (NAMRig::isPinEqPort(port)) {
      const float pinValue = NAMRig::clampPinEqValue(port, value);
      pinEqControls[port - NAMRig::kPinEqFirstPort] = pinValue;
      auto updatePin = ^{
        if (!alive || !*alive) return;
        NAMPinEQEditor* editor = pinEditors[NAMRig::pinEqPaneOf(port)];
        [editor setPortValue:pinValue forPort:port];
      };
      if ([NSThread isMainThread]) updatePin();
      else dispatch_async(dispatch_get_main_queue(), updatePin);
      return;
    }
    if (port == NAMRig::kPowerTubeCharacterPort) value = NAMRig::PowerTube::clampCharacter(value);
    if (port >= NAMRig::kTransformerControlFirstPort &&
        port < NAMRig::kTransformerControlFirstPort + NAMRig::kTransformerControlCount) {
      const size_t index = port - NAMRig::kTransformerControlFirstPort;
      const auto& c = NAMRig::kTransformerControls[index];
      const float trim = std::isfinite(value) ? std::clamp(value, c.minimum, c.maximum) : c.defaultValue;
      auto updateTransformer = ^{
        if (!alive || !*alive) return;
        transformerAdjustments[index] = trim;
        updateTransformerTelemetry(transformerProfile);
      };
      if ([NSThread isMainThread]) updateTransformer();
      else dispatch_async(dispatch_get_main_queue(), updateTransformer);
      return;
    }
    if (port == 59) {
      const bool inverted = value >= 0.5f;
      auto updatePolarity = ^{
        if (!alive || !*alive) return;
        cab2PolarityInverted = inverted;
        if (!cab2PolarityButton) return;
        cab2PolarityButton.state = inverted ? NSControlStateValueOn : NSControlStateValueOff;
        cab2PolarityButton.needsDisplay = YES;
      };
      // UI actions must update state before markModified captures an A/B snapshot.
      if ([NSThread isMainThread]) updatePolarity();
      else dispatch_async(dispatch_get_main_queue(), updatePolarity);
      return;
    }
    if (port == NAMRig::kSpatialCenterBlendPort) {
      const bool centered = value >= 0.5f;
      auto updateCenterBlend = ^{
        if (!alive || !*alive) return;
        spatialCenterBlend = centered;
        if (!spatialCenterBlendButton) return;
        spatialCenterBlendButton.state = centered ? NSControlStateValueOn : NSControlStateValueOff;
        spatialCenterBlendButton.needsDisplay = YES;
      };
      if ([NSThread isMainThread]) updateCenterBlend();
      else dispatch_async(dispatch_get_main_queue(), updateCenterBlend);
      return;
    }
    if (port == NAMRig::kCabIrAutoTrimPort) {
      const bool trimmed = value >= 0.5f;
      auto updateIrAutoTrim = ^{
        if (!alive || !*alive) return;
        cabIrAutoTrim = trimmed;
        if (!cabIrAutoTrimButton) return;
        cabIrAutoTrimButton.state = trimmed ? NSControlStateValueOn : NSControlStateValueOff;
        cabIrAutoTrimButton.needsDisplay = YES;
      };
      if ([NSThread isMainThread]) updateIrAutoTrim();
      else dispatch_async(dispatch_get_main_queue(), updateIrAutoTrim);
      return;
    }
    if ((port >= 7 && port <= 9) || port == 47) {
      const size_t slot = port == 47 ? 3 : port - 7;
      auto updatePower = ^{
        if (!alive || !*alive) return;
        if (powerButtons[slot]) {
          powerButtons[slot].state = value >= 0.5f;
          if (slot == 0) powerButtons[slot].title = value >= 0.5f ? @"ON" : @"OFF";
          powerButtons[slot].needsDisplay = YES;
        }
        if (slot == 2 || slot == 3) refreshSpeakerVisualizer();
      };
      if ([NSThread isMainThread]) updatePower();
      else dispatch_async(dispatch_get_main_queue(), updatePower);
      return;
    }
    if (port == 20 || port == 21) {   // per-stage oversample mode (0..8)
      NSPopUpButton* popup = stageOsPopup[port - 20];
      const int mode = canonicalOversampleMode((int)(value + 0.5f));
      const int idx = NAMRig::oversampleMenuIndexFromMode(mode);
      auto updateOversample = ^{
        if (!alive || !*alive) return;
        if (popup) {
          if (idx >= 0 && idx < popup.itemArray.count)
            [popup selectItemAtIndex:idx];
          NSString* role = port == 20 ? @"pedal" : @"amp";
          NSString* selected = popup.selectedItem.toolTip ?: @"";
          popup.toolTip = [NSString stringWithFormat:
              @"Sets %@-stage oversampling. %@", role, selected];
        }
        if (port == 21) {
          if (mode != ampOsCurrentMode) {
            ampOsAltMode = ampOsCurrentMode;
            ampOsCurrentMode = mode;
          }
          updateAmpOsAbButton();
        }
      };
      if ([NSThread isMainThread]) updateOversample();
      else dispatch_async(dispatch_get_main_queue(), updateOversample);
      return;
    }
    if (port == 24) {
      const int idx = NAMRig::decodeIrNormalization(value) - 1;
      auto updateNormalization = ^{
        if (!alive || !*alive) return;
        if (irNormPopup) {
          [irNormPopup selectItemAtIndex:idx];
          NSString* selected = irNormPopup.selectedItem.toolTip ?: @"";
          irNormPopup.toolTip = [NSString stringWithFormat:
              @"Sets WAV impulse-response gain handling. Changes glide smoothly. %@",
              selected];
        }
      };
      if ([NSThread isMainThread]) updateNormalization();
      else dispatch_async(dispatch_get_main_queue(), updateNormalization);
      return;
    }
    if (port == 30) {
      const int idx = NAMRig::OutputTransformer::clampProfile(
          std::isfinite(value) ? (int)std::clamp(value + 0.5f, 0.0f, 12.0f) : 0);
      auto updateTransformer = ^{
        if (!alive || !*alive) return;
        transformerProfile = idx;
        if (transformerPopup) {
          [transformerPopup selectItemAtIndex:idx];
          transformerPopup.toolTip = transformerPopup.selectedItem.toolTip;
        }
        if (deckTransformerPopup) {
          [deckTransformerPopup selectItemAtIndex:idx];
          deckTransformerPopup.toolTip = deckTransformerPopup.selectedItem.toolTip;
        }
        updateTransformerTelemetry(idx);
      };
      if ([NSThread isMainThread]) updateTransformer();
      else dispatch_async(dispatch_get_main_queue(), updateTransformer);
      return;
    }
    if (port == 42) {
      const int idx = std::isfinite(value)
          ? NAMRig::SpeakerDynamics::clampProfile((int)(std::clamp(
                value, 0.0f, static_cast<float>(NAMRig::SpeakerDynamics::kProfileCount - 1)) + 0.5f))
          : NAMRig::SpeakerDynamics::kCaptured;
      auto updateSpeaker = ^{
        if (!alive || !*alive) return;
        if (speakerProfilePopup) {
          [speakerProfilePopup selectItemAtIndex:idx];
          speakerProfilePopup.toolTip = speakerProfilePopup.selectedItem.toolTip;
        }
        if (deckSpeakerProfilePopup) {
          [deckSpeakerProfilePopup selectItemAtIndex:idx];
          deckSpeakerProfilePopup.toolTip = deckSpeakerProfilePopup.selectedItem.toolTip;
        }
        refreshSpeakerVisualizer();
      };
      if ([NSThread isMainThread]) updateSpeaker();
      else dispatch_async(dispatch_get_main_queue(), updateSpeaker);
      return;
    }
    if (port == NAMRig::kSpeakerProfileBPort) {
      const int idx = std::isfinite(value)
          ? NAMRig::SpeakerDynamics::clampProfileB((int)(std::clamp(
                value, 0.0f, static_cast<float>(NAMRig::SpeakerDynamics::kProfileBCount - 1)) + 0.5f))
          : NAMRig::SpeakerDynamics::kMatchCabA;
      auto updateSpeakerB = ^{
        if (!alive || !*alive) return;
        speakerBProfile = idx;
        if (deckSpeakerBProfilePopup) {
          [deckSpeakerBProfilePopup selectItemAtIndex:idx];
          deckSpeakerBProfilePopup.toolTip = deckSpeakerBProfilePopup.selectedItem.toolTip;
        }
        refreshSpeakerVisualizer();
      };
      if ([NSThread isMainThread]) updateSpeakerB();
      else dispatch_async(dispatch_get_main_queue(), updateSpeakerB);
      return;
    }
    if (port == NAMRig::kCabLowCutSlopePort || port == NAMRig::kCabHighCutSlopePort) {
      const int slope = NAMRig::clampCabCutSlope(value);
      const bool isLow = (port == NAMRig::kCabLowCutSlopePort);
      auto updateSlope = ^{
        if (!alive || !*alive) return;
        NSPopUpButton* popup = isLow ? cabLowCutSlopePopup : cabHighCutSlopePopup;
        if (isLow) cabLowCutSlope = slope;
        else cabHighCutSlope = slope;
        if (popup && slope < popup.numberOfItems) {
          [popup selectItemAtIndex:slope];
          popup.toolTip = popup.selectedItem.toolTip;
        }
        if (cabConsoleVisualizer) {
          if (isLow) cabConsoleVisualizer.lowCutSlope = slope;
          else cabConsoleVisualizer.highCutSlope = slope;
          cabConsoleVisualizer.needsDisplay = YES;
        }
      };
      if ([NSThread isMainThread]) updateSlope();
      else dispatch_async(dispatch_get_main_queue(), updateSlope);
      return;
    }
    // Map the port to its knob index (ports 10/11 are auto-cab, no-ops in UI).
    ssize_t index = -1;
    for (size_t k = 0; k < kRigKnobCount; ++k)
      if (kRigKnobPorts[k] == port) { index = (ssize_t)k; break; }
    if (index < 0) return;
    auto updateKnob = ^{
      if (!alive || !*alive) return;
      if (port == NAMRig::kPowerTubeCharacterPort) {
        powerTubeCharacter = value;
        if (powerTubeVisualizer) powerTubeVisualizer.character = value;
      }
      bool toneKnobChanged = false;
      if (port >= 12 && port <= 14) {
        toneKnobChanged = toneEqKnobValues[port - 12] != value;
        toneEqKnobValues[port - 12] = value;
      }
      if (knobs[index]) knobs[index].floatValue = value;
      if (!knobFieldEditing[index] && valueLabels[index])
        valueLabels[index].stringValue = rigKnobValueText(port, value);

      if (deckKnobs[index]) deckKnobs[index].floatValue = value;
      if (!deckKnobFieldEditing[index] && deckValueLabels[index])
        deckValueLabels[index].stringValue = rigKnobValueText(port, value);
      if (toneKnobChanged) synchronizeToneEq(false);

      if (delayVisualizer && (port >= 50 && port <= 53)) {
        if (port == 50) delayVisualizer.timeMs = value;
        else if (port == 51) delayVisualizer.feedback = value;
        else if (port == 52) delayVisualizer.damping = value;
        else if (port == 53) delayVisualizer.mix = value;
        delayVisualizer.needsDisplay = YES;
      }
      if (reverbVisualizer && (port >= 54 && port <= 58)) {
        if (port == 54) reverbVisualizer.mix = value;
        else if (port == 55) reverbVisualizer.decay = value;
        else if (port == 56) reverbVisualizer.size = value;
        else if (port == 57) reverbVisualizer.damping = value;
        else if (port == 58) reverbVisualizer.preDelay = value;
        reverbVisualizer.needsDisplay = YES;
      }
      if (spatialVisualizer && (port == 32 || port == 33)) {
        if (port == 32) spatialVisualizer.width = value;
        else if (port == 33) spatialVisualizer.room = value;
        spatialVisualizer.needsDisplay = YES;
      }
      if (powerVisualizer && (port == 36 || port == 37 || port == 38 || port == 41)) {
        if (port == 36) powerVisualizer.sag = value;
        else if (port == 37) powerVisualizer.bias = value;
        else if (port == 38) powerVisualizer.feedback = value;
        else if (port == 41) powerVisualizer.master = value;
        powerVisualizer.needsDisplay = YES;
      }
      if (port == 38) refreshSpeakerVisualizer();
      if (compressorVisualizer && (port == 28 || port == NAMRig::kCompressorAttackPort ||
                                   port == NAMRig::kCompressorReleasePort)) {
        if (port == 28) compressorVisualizer.amount = value;
        else if (port == NAMRig::kCompressorAttackPort) compressorVisualizer.attack = value;
        else if (port == NAMRig::kCompressorReleasePort) compressorVisualizer.releaseTime = value;
        compressorVisualizer.needsDisplay = YES;
      }
      if (postCompressorVisualizer && port >= NAMRig::kPostCompressorFirstPort &&
          port <= NAMRig::kPostCompressorReleasePort) {
        if (port == NAMRig::kPostCompressorAmountPort) postCompressorVisualizer.amount = value;
        else if (port == NAMRig::kPostCompressorAttackPort) postCompressorVisualizer.attack = value;
        else postCompressorVisualizer.releaseTime = value;
        postCompressorVisualizer.needsDisplay = YES;
      }
      if (sculptVisualizer && (port == 39 || port == 40 || port == NAMRig::kMidPushPort)) {
        if (port == 39) sculptVisualizer.bright = value;
        else if (port == 40) sculptVisualizer.inputEq = value;
        else if (port == NAMRig::kMidPushPort) sculptVisualizer.midPush = value;
        sculptVisualizer.needsDisplay = YES;
      }
      if (boostVisualizer && ((port >= NAMRig::kOverdriveDrivePort &&
                               port <= NAMRig::kOverdriveLevelPort) ||
                              port == NAMRig::kOverdriveTightPort ||
                              port == NAMRig::kOverdriveVoicingPort)) {
        if (port == NAMRig::kOverdriveDrivePort) boostVisualizer.drive = value;
        else if (port == NAMRig::kOverdriveTightPort) boostVisualizer.tight = value;
        else if (port == NAMRig::kOverdriveTonePort) boostVisualizer.tone = value;
        else if (port == NAMRig::kOverdriveLevelPort) boostVisualizer.level = value;
        else if (port == NAMRig::kOverdriveVoicingPort) boostVisualizer.voicing = (int)value;
        boostVisualizer.needsDisplay = YES;
      }
      if (sculptVisualizer && (port >= NAMRig::kOverdriveDrivePort &&
                               port <= NAMRig::kOverdriveLevelPort)) {
        if (port == NAMRig::kOverdriveDrivePort) sculptVisualizer.odDrive = value;
        else if (port == NAMRig::kOverdriveTonePort) sculptVisualizer.odTone = value;
        else sculptVisualizer.odLevel = value;
        sculptVisualizer.needsDisplay = YES;
        if (port == NAMRig::kOverdriveDrivePort) refreshSculptOverdriveIndicator();
      }
      if (speakerVisualizer && (port >= 43 && port <= 46)) {
        if (port == 43) speakerVisualizer.drive = value;
        else if (port == 44) speakerVisualizer.comp = value;
        else if (port == 45) speakerVisualizer.thump = value;
        else if (port == 46) speakerVisualizer.resonance = value;
        speakerVisualizer.needsDisplay = YES;
      }
      if (cabConsoleVisualizer && (port == 25 || port == 48 || port == 49 || port == 26 || port == 27)) {
        if (port == 25) cabConsoleVisualizer.cabALevel = value;
        else if (port == 48) cabConsoleVisualizer.cabBLevel = value;
        else if (port == 49) cabConsoleVisualizer.alignDelay = value;
        else if (port == 26) cabConsoleVisualizer.lowCut = value;
        else if (port == 27) cabConsoleVisualizer.highCut = value;
        cabConsoleVisualizer.needsDisplay = YES;
      }
    };
    if ([NSThread isMainThread]) updateKnob();
    else dispatch_async(dispatch_get_main_queue(), updateKnob);
  }
};
#endif
