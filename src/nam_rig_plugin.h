#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

#include <lv2/atom/atom.h>
#include <lv2/atom/forge.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/core/lv2.h>
#include <lv2/log/log.h>
#include <lv2/log/logger.h>
#include <lv2/options/options.h>
#include <lv2/patch/patch.h>
#include <lv2/state/state.h>
#include <lv2/units/units.h>
#include <lv2/urid/urid.h>

#include "oversample.h"
#include "oversample_modes.h"
#include "rate_adapter.h"
#include "amp_engine_mode.h"
#include "drop_pitch.h"
#include "model_band_limit.h"
#include "dynamics.h"
#include "palm_pocket.h"
#include "master_output.h"
#include "amp_advanced.h"
#include "output_transformer.h"
#include "overdrive.h"
#include "pin_eq.h"
#include "tuner_protocol.h"
#include "metronome.h"
#include "space_fx.h"
#include "speaker_dynamics.h"
#include "rack_controls.h"
#include "rig_dsp_cache.h"
#include "spatial_stereo.h"
#include <lv2/worker/worker.h>

#include <NeuralAudio/NeuralModel.h>

#define NAM_RIG_URI "http://github.com/mikeoliphant/neural-amp-modeler-lv2#rig"
#define NAM_RIG_PEDAL_URI NAM_RIG_URI "-pedal-model"
#define NAM_RIG_AMP_URI NAM_RIG_URI "-amp-model"
#define NAM_RIG_CAB_URI NAM_RIG_URI "-cab-model"
#define NAM_RIG_CAB2_URI NAM_RIG_URI "-cab2-model"
#define NAM_RIG_TUNER_NOTE_URI NAM_RIG_URI "-tuner-note"
#define NAM_RIG_TUNER_CENTS_URI NAM_RIG_URI "-tuner-cents"
#define NAM_RIG_INPUT_DB_URI NAM_RIG_URI "-input-db"
#define NAM_RIG_PRE_AMP_DB_URI NAM_RIG_URI "-pre-amp-db"
#define NAM_RIG_POST_AMP_DB_URI NAM_RIG_URI "-post-amp-db"
#define NAM_RIG_OUTPUT_DB_URI NAM_RIG_URI "-output-db"

namespace NAMRig {
class WavIR;
class CabinetWorker;
class PolyphaseWorker;
static constexpr unsigned int MAX_FILE_NAME = 1024;

enum class Stage : uint32_t { Pedal = 0, Amp = 1, Cab = 2, Cab2 = 3, Pedal2 = 4, Pedal3 = 5, Count = 6 };
static constexpr size_t kStageCount = static_cast<size_t>(Stage::Count);
// Pedal, Amp and Cab form the serial chain; Cab2 runs parallel to Cab.
static constexpr size_t kSerialStageCount = 3;

enum LV2WorkType : uint32_t { kWorkTypeLoad, kWorkTypeSwitch, kWorkTypeFree };

struct LV2LoadModelMsg {
  LV2WorkType type;
  Stage stage;
  int32_t oversampleMode;
  uint64_t generation;
  char path[MAX_FILE_NAME];
  bool trimIrSilence = false;
};

struct LV2SwitchModelMsg {
  LV2WorkType type;
  Stage stage;
  int32_t oversampleMode;
  uint64_t generation;
  char path[MAX_FILE_NAME];
  NeuralAudio::NeuralModel* model;
  WavIR* ir;
  WavIR* irRight;
  bool fullRig;
  // > 0: the model cannot be rate-adapted (not a WaveNet) and must run at
  // this sample rate through a DOWN -> model -> UP native-rate domain.
  float nativeRate;
  bool trimIrSilence = false;
};

struct LV2FreeModelMsg {
  LV2WorkType type;
  NeuralAudio::NeuralModel* model;
  WavIR* ir;
  WavIR* irRight;
};

// One-pole DC blocker (~5 Hz high-pass). NAM models routinely emit a small
// DC offset, and the oversampling converters pass DC at exactly unity gain,
// so the offset survives to the output unless a stage removes it.
struct DcBlocker {
  double r = 0.9993;  // exp(-2*pi*5/rate), set at initialize()
  double x1 = 0.0, y1 = 0.0;
  float process(float x) {
    return static_cast<float>(processSample(static_cast<double>(x)));
  }
  double processSample(double x) {
    const double y = x - x1 + r * y1;
    x1 = x;
    y1 = y;
    return y;
  }
  void reset() { x1 = 0.0; y1 = 0.0; }
  void setRate(double rate) {
    r = std::exp(-2.0 * 3.14159265358979323846 * 5.0 / rate);
  }
};

// Second-order biquad (transposed direct form II, double precision).
// At zero gain the caller bypasses the filter entirely, so neutral EQ stays bit-transparent.
struct Biquad {
  double b0 = 0.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
  double z1 = 0.0, z2 = 0.0;
  float process(float x) {
    return static_cast<float>(processSample(static_cast<double>(x)));
  }
  double processSample(double x) {
    const double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
  void reset() { z1 = 0.0; z2 = 0.0; }
};

class Plugin {
public:
  struct Ports {
    const LV2_Atom_Sequence* control;
    LV2_Atom_Sequence* notify;
    const float* audio_in;
    float* audio_out;
    float* input_level;
    float* output_level;
    float* quality_scale;   // fixed at 1.0 (layout-compat only; DSP ignores it)
    float* pedal_enabled;
    float* amp_enabled;
    float* cab_enabled;
    float* auto_cab;
    float* cab_auto_bypassed;
    float* bass;
    float* mid;
    float* treble;
    float* gate_threshold;
    float* tuner_enable;    // in:  UI toggle (0/1)
    float* tuner_note;      // out: MIDI note number, -1 = no pitch
    float* tuner_cents;     // out: detune in cents [-50, +50]
    float* oversample_mode_legacy;  // in: port 19, old global mode — IGNORED by
                                    //     the DSP (kept so the TTL's port list
                                    //     matches this struct POSITIONALLY:
                                    //     connectPort writes field N from port
                                    //     N, so this placeholder MUST stay at
                                    //     index 19 or every port after it
                                    //     shifts — that bug silently ate the
                                    //     amp mode and corrupted sampleRate)
    float* pedal_oversample;   // in: port 20, pedal mode (0..8, decodeOversample)
    float* amp_oversample;     // in: port 21, amp mode (0..8); cab follows amp
    float* amp_drive;          // in: port 22, gain between pedal and amp (dB)
    float* gate_release;       // in: port 23, expander release time (ms)
    float* ir_normalization;   // in: port 24, 1 peak / 2 loudness; legacy 0/3 -> loudness
    float* cab_level;          // in: port 25, post-cab trim (dB)
    float* cab_low_cut;        // in: port 26, Hz (0 = off)
    float* cab_high_cut;       // in: port 27, Hz (20 kHz = off)
    float* compressor;         // in: port 28, one-knob amount (0..100%)
    float* latency;            // out: port 29, lv2:latency (frames, for host PDC)
    float* transformer_type;   // in: port 30, output-transformer profile (0..12)
    float* audio_out_r;        // out: port 31, right channel (dual-mono foundation)
    float* stereo_width;       // in: port 32, stereo width (0..100%)
    float* room;               // in: port 33, stereo early-reflection amount (0..100%)
    float* presence;           // in: port 34, post-amp high-frequency feedback voicing (dB)
    float* depth;              // in: port 35, post-amp low-frequency feedback voicing (dB)
    float* sag;                // in: port 36, dynamic supply compression (0..100%)
    float* bias;               // in: port 37, asymmetric power-stage bias (-100..100%)
    float* negative_feedback;  // in: port 38, low-frequency corrective feedback (0..100%)
    float* bright;             // in: port 39, pre-amp high-frequency lift (0..100%)
    float* input_eq;           // in: port 40, pre-amp low-cut shaping (0..100%)
    float* master;             // in: port 41, virtual power-stage drive (0..100%)
    float* speaker_profile;    // in: port 42, Captured/Auto/generic load profile
    float* speaker_drive;      // in: port 43, frequency-dependent breakup (0..100%)
    float* speaker_compression;// in: port 44, excursion compression (0..100%)
    float* speaker_thump;      // in: port 45, low-frequency excursion (0..100%)
    float* speaker_resonance;  // in: port 46, impedance-curve strength (0..100%)
    float* cab2_enabled;       // in: port 47, second cabinet slot toggle
    float* cab2_level;         // in: port 48, second cabinet trim (dB)
    float* cab2_delay;         // in: port 49, alignment (ms); negative delays A
    float* delay_time;         // in: port 50, ms
    float* delay_feedback;     // in: port 51, %
    float* delay_damping;      // in: port 52, %
    float* delay_mix;          // in: port 53, % (0 = off)
    float* reverb_mix;         // in: port 54, % (0 = off)
    float* reverb_decay;       // in: port 55, %
    float* reverb_size;        // in: port 56, %
    float* reverb_damping;     // in: port 57, %
    float* reverb_predelay;    // in: port 58, ms
    float* cab2_polarity;      // in: port 59, invert both Cab B channels (0/1)
    std::array<float*, kTransformerControlCount> transformer_adjustments; // in: ports 60..70
    std::array<float*, kRackCount> rack_enabled; // in: ports 71..79
    float* power_tube_type;      // in: port 80, Captured/6L6-inspired/EL34-inspired
    float* power_tube_character; // in: port 81, added character (0..100%)
    float* mid_push;             // in: port 82, pre-amp midrange bell (0..100%)
    std::array<float*, kPinEqPortCount> pin_eq; // in: ports 83..178, graph pin EQ bands
    float* od_drive;             // in: port 179, Sculpt overdrive drive (0..100%, 0 = distortionless boost)
    float* od_tone;              // in: port 180, Sculpt overdrive tone (0..100%)
    float* od_level;             // in: port 181, Sculpt overdrive level (dB)
    float* compressor_attack;    // in: port 182, attack time (ms, 1..100)
    float* compressor_release;   // in: port 183, release time (ms, 10..1000)
    float* compressor_enabled;   // in: port 184, compressor bypass (0 = bypass, 1 = on)
    float* od_enabled;           // in: port 185, pre-amp boost bypass (0 = bypass, 1 = on)
    float* post_compressor;         // in: port 186, stereo post-cab amount (%)
    float* post_compressor_attack;  // in: port 187, ms
    float* post_compressor_release; // in: port 188, ms
    float* post_compressor_enabled; // in: port 189, independent bypass
    float* od_tight;                // in: port 190, Sculpt overdrive tight cut (Hz, 100..1500)
    float* od_voicing;              // in: port 191, Sculpt overdrive diode voicing (0=TS, 1=SD-1, 2=LED, 3=Ge, 4=Clean)
    float* pedal2_enabled;
    float* pedal3_enabled;
    float* pedal_order;
    float* output_ceiling;
    float* output_balance;
    float* output_reduction;
    std::array<float*, kToneEqControlCount> tone_eq;
    float* drop_pitch;
    float* model_band_limit;
    float* drop_pitch_attack;
    float* drop_pitch_sustain;
    float* model_band_limit_cutoff;
    float* model_band_limit_slope;
    float* model_band_limit_ripple;
    float* spatial_center_blend;
    float* speaker_profile_b;
    float* cab_low_cut_slope;
    float* cab_high_cut_slope;
    float* cab_ir_auto_trim;
  };
  static_assert(std::is_standard_layout_v<Ports>);
  static_assert(offsetof(Ports, amp_drive) == 22 * sizeof(void*));
  static_assert(offsetof(Ports, compressor) == 28 * sizeof(void*));
  static_assert(offsetof(Ports, latency) == 29 * sizeof(void*));
  static_assert(offsetof(Ports, transformer_type) == 30 * sizeof(void*));
  static_assert(offsetof(Ports, audio_out_r) == 31 * sizeof(void*));
  static_assert(offsetof(Ports, stereo_width) == 32 * sizeof(void*));
  static_assert(offsetof(Ports, room) == 33 * sizeof(void*));
  static_assert(offsetof(Ports, master) == 41 * sizeof(void*));
  static_assert(offsetof(Ports, speaker_resonance) == 46 * sizeof(void*));
  static_assert(offsetof(Ports, cab2_enabled) == 47 * sizeof(void*));
  static_assert(offsetof(Ports, reverb_predelay) == 58 * sizeof(void*));
  static_assert(offsetof(Ports, cab2_polarity) == 59 * sizeof(void*));
  static_assert(offsetof(Ports, transformer_adjustments) == kTransformerControlFirstPort * sizeof(void*));
  static_assert(offsetof(Ports, rack_enabled) == kRackControlFirstPort * sizeof(void*));
  static_assert(offsetof(Ports, power_tube_type) == kPowerTubeTypePort * sizeof(void*));
  static_assert(offsetof(Ports, power_tube_character) == kPowerTubeCharacterPort * sizeof(void*));
  static_assert(offsetof(Ports, mid_push) == kMidPushPort * sizeof(void*));
  static_assert(offsetof(Ports, pin_eq) == kPinEqFirstPort * sizeof(void*));
  static_assert(offsetof(Ports, od_drive) == kOverdriveDrivePort * sizeof(void*));
  static_assert(offsetof(Ports, od_level) == kOverdriveLevelPort * sizeof(void*));
  static_assert(offsetof(Ports, compressor_attack) == kCompressorAttackPort * sizeof(void*));
  static_assert(offsetof(Ports, compressor_release) == kCompressorReleasePort * sizeof(void*));
  static_assert(offsetof(Ports, compressor_enabled) == kCompressorEnabledPort * sizeof(void*));
  static_assert(offsetof(Ports, od_enabled) == kOverdriveEnabledPort * sizeof(void*));
  static constexpr uint32_t kPortCount = kRigControlPortCount;
  static_assert(kRackControlFirstPort == kTransformerControlFirstPort + kTransformerControlCount);
  static_assert(kRackControlFirstPort + static_cast<size_t>(Rack::PowerTube) == 79);
  static_assert(kPowerTubeTypePort == kRackControlFirstPort + kRackCount);
  static_assert(kPowerTubeCharacterPort == kPowerTubeTypePort + 1);
  static_assert(kMidPushPort == kPowerTubeCharacterPort + 1);
  static_assert(kPinEqFirstPort == kMidPushPort + 1);
  static_assert(kOverdriveDrivePort == kPinEqFirstPort + kPinEqPortCount);
  static_assert(kOverdriveTonePort == kOverdriveDrivePort + 1);
  static_assert(kOverdriveLevelPort == kOverdriveTonePort + 1);
  static_assert(kCompressorAttackPort == kOverdriveLevelPort + 1);
  static_assert(kCompressorReleasePort == kCompressorAttackPort + 1);
  static_assert(kCompressorEnabledPort == kCompressorReleasePort + 1);
  static_assert(kOverdriveEnabledPort == kCompressorEnabledPort + 1);
  static_assert(offsetof(Ports, post_compressor) == kPostCompressorAmountPort * sizeof(void*));
  static_assert(offsetof(Ports, post_compressor_attack) == kPostCompressorAttackPort * sizeof(void*));
  static_assert(offsetof(Ports, post_compressor_release) == kPostCompressorReleasePort * sizeof(void*));
  static_assert(offsetof(Ports, post_compressor_enabled) == kPostCompressorEnabledPort * sizeof(void*));
  static_assert(offsetof(Ports, od_tight) == kOverdriveTightPort * sizeof(void*));
  static_assert(offsetof(Ports, od_voicing) == kOverdriveVoicingPort * sizeof(void*));
  static_assert(kPostCompressorFirstPort == kOverdriveEnabledPort + 1);
  static_assert(kOverdriveTightPort == kPostCompressorEnabledPort + 1);
  static_assert(kOverdriveVoicingPort == kOverdriveTightPort + 1);
  static_assert(offsetof(Ports, output_ceiling) == kOutputCeilingPort * sizeof(void*));
  static_assert(offsetof(Ports, output_balance) == kOutputBalancePort * sizeof(void*));
  static_assert(offsetof(Ports, output_reduction) == kOutputReductionPort * sizeof(void*));
  static_assert(kOutputCeilingPort == kPedalOrderPort + 1);
  static_assert(offsetof(Ports, tone_eq) == kToneEqModePort * sizeof(void*));
  static_assert(offsetof(Ports, drop_pitch) == kDropPitchPort * sizeof(void*));
  static_assert(kDropPitchPort == kToneEqModePort + kToneEqControlCount);
  static_assert(offsetof(Ports, model_band_limit) == kModelBandLimitPort * sizeof(void*));
  static_assert(kModelBandLimitPort == kDropPitchPort + 1);
  static_assert(offsetof(Ports, drop_pitch_attack) == kDropPitchAttackPort * sizeof(void*));
  static_assert(kDropPitchAttackPort == kModelBandLimitPort + 1);
  static_assert(offsetof(Ports, drop_pitch_sustain) == kDropPitchSustainPort * sizeof(void*));
  static_assert(kDropPitchSustainPort == kDropPitchAttackPort + 1);
  static_assert(offsetof(Ports, model_band_limit_cutoff) == kModelBandLimitCutoffPort * sizeof(void*));
  static_assert(kModelBandLimitCutoffPort == kDropPitchSustainPort + 1);
  static_assert(offsetof(Ports, model_band_limit_slope) == kModelBandLimitSlopePort * sizeof(void*));
  static_assert(kModelBandLimitSlopePort == kModelBandLimitCutoffPort + 1);
  static_assert(offsetof(Ports, model_band_limit_ripple) == kModelBandLimitRipplePort * sizeof(void*));
  static_assert(kModelBandLimitRipplePort == kModelBandLimitSlopePort + 1);
  static_assert(offsetof(Ports, spatial_center_blend) == kSpatialCenterBlendPort * sizeof(void*));
  static_assert(kSpatialCenterBlendPort == kModelBandLimitRipplePort + 1);
  static_assert(offsetof(Ports, speaker_profile_b) == kSpeakerProfileBPort * sizeof(void*));
  static_assert(kSpeakerProfileBPort == kSpatialCenterBlendPort + 1);
  static_assert(offsetof(Ports, cab_low_cut_slope) == kCabLowCutSlopePort * sizeof(void*));
  static_assert(kCabLowCutSlopePort == kSpeakerProfileBPort + 1);
  static_assert(offsetof(Ports, cab_high_cut_slope) == kCabHighCutSlopePort * sizeof(void*));
  static_assert(kCabHighCutSlopePort == kCabLowCutSlopePort + 1);
  static_assert(offsetof(Ports, cab_ir_auto_trim) == kCabIrAutoTrimPort * sizeof(void*));
  static_assert(kCabIrAutoTrimPort == kCabHighCutSlopePort + 1);
  static_assert(kPortCount == kCabIrAutoTrimPort + 1);
  static_assert(sizeof(Ports) == kPortCount * sizeof(void*));

  Ports ports = {};
  // Rate of all internal DSP. It equals hostSampleRate except for sessions of
  // the 44.1 kHz family, which run at the matching 48 kHz-family rate.
  double sampleRate = 0.0;
  double hostSampleRate = 0.0;
  LV2_URID_Map* map = nullptr;
  LV2_Log_Logger logger = {};
  LV2_Worker_Schedule* schedule = nullptr;

  std::array<NeuralAudio::NeuralModelLoader, kStageCount> loaders;
  std::array<NeuralAudio::NeuralModel*, kStageCount> models{};
  std::array<WavIR*, kStageCount> irs{};
  std::array<WavIR*, kStageCount> irsRight{};
  std::array<std::string, kStageCount> modelPaths;
  bool ampIsFullRig = false;

  Plugin();
  ~Plugin();

  bool initialize(double rate, const LV2_Feature* const* features) noexcept;
  void setSampleRateAndReload(double rate) noexcept;
  void setMaxBufferSize(int size) noexcept;
  void process(uint32_t sampleCount, uint64_t cabinetDeadlineTicks = 0) noexcept;
  bool rateAdapted() const noexcept { return hostRateAdapted; }
  int appliedSpeakerProfile() const noexcept { return speakerApplied; }
  int appliedSpeakerBProfile() const noexcept { return speakerBApplied; }
  enum class TransitionPhase { Steady, FadeOut, FadeIn };
  TransitionPhase currentTransitionPhase() const noexcept { return transitionPhase; }
  // The standalone host owns this executor; change it only with audio stopped.
  void setCabinetWorker(CabinetWorker* worker) noexcept { cabinetWorker = worker; }
  void setPolyphaseWorker(PolyphaseWorker* worker) noexcept { polyphaseWorker = worker; }
  void writePath(Stage stage);
  void writeAllPaths();

  static uint32_t optionsGet(LV2_Handle instance, LV2_Options_Option* options);
  static uint32_t optionsSet(LV2_Handle instance, const LV2_Options_Option* options);
  static LV2_Worker_Status work(LV2_Handle instance,
                                LV2_Worker_Respond_Function respond,
                                LV2_Worker_Respond_Handle handle,
                                uint32_t size,
                                const void* data);
  static LV2_Worker_Status workResponse(LV2_Handle instance, uint32_t size, const void* data);
  static LV2_State_Status save(LV2_Handle instance,
                               LV2_State_Store_Function store,
                               LV2_State_Handle handle,
                               uint32_t flags,
                               const LV2_Feature* const* features);
  static LV2_State_Status restore(LV2_Handle instance,
                                  LV2_State_Retrieve_Function retrieve,
                                  LV2_State_Handle handle,
                                  uint32_t flags,
                                  const LV2_Feature* const* features);

private:
  CabinetWorker* cabinetWorker = nullptr;
  PolyphaseWorker* polyphaseWorker = nullptr;
  uint64_t cabinetDeadlineTicks = 0;
  struct URIs {
    LV2_URID atomObject;
    LV2_URID atomInt;
    LV2_URID atomPath;
    LV2_URID atomURID;
    LV2_URID maxBlockLength;
    LV2_URID patchSet;
    LV2_URID patchGet;
    LV2_URID patchProperty;
    LV2_URID patchValue;
    LV2_URID unitsFrame;
    std::array<LV2_URID, kStageCount> stagePath;
    LV2_URID atomFloat;
    LV2_URID tunerNote;
    LV2_URID tunerCents;
    LV2_URID tunerLive, tunerConfidence, tunerLevel, tunerTone, tunerToneGain;
    LV2_URID metronomeEnable, metronomeBpm, metronomeBeats, metronomeSubdivision, metronomeAccent, metronomeGain, metronomeBeat;
    LV2_URID inputDb;
    LV2_URID preAmpDb;
    LV2_URID postAmpDb;
    LV2_URID outputDb;
  } uris{};

  LV2_Atom_Forge forge{};
  LV2_Atom_Forge_Frame sequenceFrame{};
  std::array<bool, kStageCount> notifyPending{};
  float smoothedInputLevel = 1.0f;
  float smoothedOutputLevel = 1.0f;
  MasterOutput masterOutput;
  float smoothedAmpDrive = 1.0f;
  float smoothedCabLevel = 1.0f;
  // Rate-independent ~2 ms one-pole coefficient for the input/output trims
  // (a fixed per-sample constant would halve the time constant at 96 kHz).
  float trimSmoothCoeff = 0.01f;
  int blockRounding = 0;
  DbGainCache inputGainCache, outputGainCache, ampGainCache, cabGainCache, cab2GainCache;
  // Cab B's worker exclusively owns index 3 until its synchronous wait returns.
  std::array<DbGainCache, kStageCount> modelInputGainCache, modelOutputGainCache;
  RigRateCache rateCache;
  CompressorTimingCache compressorTimingCache;
  AmpDriveRateCache ampDriveRateCache;
  WidthGainCache widthGainCache;
  DcBlocker dcBlocker, dcBlockerR;
  std::array<DcBlocker, kStageCount> stageDc{};
  std::array<double, kStageCount> stageDcRate{};
  Biquad bassEq, midEq, trebleEq;
  Biquad bassEqR, midEqR, trebleEqR;
  Biquad cabLowCutEq, cabLowCutEq2, cabHighCutEq, cabHighCutEq2;
  Biquad cabLowCutEqR, cabLowCutEq2R, cabHighCutEqR, cabHighCutEq2R;
  // Smoothed post-EQ and cab-cut settings; coefficients update per chunk.
  float smoothedBass = 0.0f, smoothedMid = 0.0f, smoothedTreble = 0.0f;
  float appliedBass = 0.0f, appliedMid = 0.0f, appliedTreble = 0.0f;
  float smoothedLowCut = 0.0f, smoothedHighCut = 20000.0f;
  float appliedLowCut = -1.0f, appliedHighCut = -1.0f;
  int appliedLowCutSlope = -1, appliedHighCutSlope = -1;
  float smoothedCab2Level = 1.0f;
  float smoothedCab2Polarity = 1.0f;
  float smoothedWidth = 0.0f;
  std::vector<float> postL, postR, preCab, cabBL, cabBR;
  AlignDelay cabAlign, cab2Align;
  StereoDelay delayFx;
  PlateReverb reverbFx;
  NoiseGate noiseGate;
  PalmPocketTightener palmPocket;
  DropPitch dropPitch;
  std::array<ModelBandLimit, kStageCount> modelBandLimit;
  bool modelBandLimitOn = false;
  ModelBandLimit::Params modelBandLimitParams{};
  StereoCompressor postCompressor;
  MonoCompressor preCompressor;
  AmpAdvanced ampAdvanced;
  Overdrive overdrive;  // Sculpt's TS-style drive, ahead of Amp Drive
  OutputTransformer outputTransformer;
  // Graph pin EQs: Sculpt and Transformer run in the amp's domain, Console at base rate.
  PinEq sculptPins, transformerPins, consolePins, speakerPins, speakerPinsB;
  ToneEq tonePins;
  SpeakerDynamics speakerDynamics;
  SpeakerDynamics speakerDynamicsB;
  int transformerRequested = OutputTransformer::kCaptured;
  int transformerApplied = OutputTransformer::kCaptured;
  bool transformerLatched = false;
  int speakerRequested = SpeakerDynamics::kCaptured;
  int speakerApplied = SpeakerDynamics::kCaptured;
  int speakerBRequested = SpeakerDynamics::kCaptured;
  int speakerBApplied = SpeakerDynamics::kCaptured;
  bool speakerLatched = false;
  int tubeRequested = PowerTube::kCaptured;
  int tubeApplied = PowerTube::kCaptured;
  bool tubeLatched = false;
  float calibrationDbuRequested = EngineMode::kDefaultInputCalibrationDbu;
  float calibrationDbuApplied = EngineMode::kDefaultInputCalibrationDbu;
  bool calibrationLatched = false;
  uint32_t upgradesRequested = EngineMode::kDefaultUpgradesMask;
  uint32_t upgradesApplied = EngineMode::kDefaultUpgradesMask;
  bool upgradesLatched = false;
  void applyUpgradeTransitions(uint32_t diff, bool& shelfSnapNeeded) noexcept;
  // Largest block of the internal DSP, and the host block it was derived from.
  int32_t maxBufferSize = 512;
  int32_t hostMaxBufferSize = 512;

  void processCore(uint32_t sampleCount, uint64_t cabinetDeadlineTicks) noexcept;
  void configureHostRateAdapter() noexcept;
  bool hostRateAdapted = false;
  static constexpr uint32_t kAdapterMinCapacity = 8192;
  static constexpr size_t kAdapterQueue = 8;
  uint32_t adapterCapacity = 0;
  RationalResampler adapterIn;
  std::array<RationalResampler, 2> adapterOut;
  std::vector<float> adapterInput;
  std::array<std::vector<float>, 2> adapterCore;
  std::array<std::vector<float>, 2> adapterBack;
  std::array<std::array<float, kAdapterQueue>, 2> adapterQueue{};
  size_t adapterQueued = 0;
  std::vector<uint8_t> adapterNotify;
  LV2_Atom_Sequence adapterEmptyControl = {};

  // Tuner: analyzes the RAW input signal (before gate/trim/stages/EQ).
  // Front end: 2-pole×2 lowpass then decimate to ~12 kHz (kills harmonics →
  // fewer octave errors, and makes low E comfortably inside the lag range),
  // then McLeod Pitch Method (NSDF) over a 3072-sample decimated ring.
  // Results land on output ports 17/18 + patch:Set atoms for the UI. Only
  // runs while tuner_enable is on.
  struct Tuner {
    static constexpr int kBuf = 3072;        // decimated-domain ring length
    static constexpr int kWindow = 1024;     // NSDF correlation window (matches tests/test_tuner_mpm.py)
    static constexpr int kMinTau = 8;        // ~1500 Hz top
    static constexpr int kMaxTau = 480;      // Covers the 30 Hz lower bound at every supported sample rate
    static constexpr int kSettleLag = 300;   // Preserve the accepted-readout acquisition cadence.
    static constexpr int kMissLimit = 8;     // failed analyses before the display clears (~240 ms)
    std::array<float, kBuf> ring{};
    int ringPos = 0;
    int filled = 0;
    bool wasEnabled = false;
    int samplesSinceAnalysis = 0;   // raw-sample hop counter (rate-independent cadence)
    int decimPhase = 0;             // raw-sample counter for decimation
    float lastNote = -1.0f, lastCents = 0.0f;
    float livePitch = -1.0f, confidence = 0.0f;
    uint32_t telemetrySamples = 0;
    float sentNote = -99.0f;        // last values pushed over notify (change gate)
    float sentCentsQ = -99.0f;
    float noteHist[3] = {-1.f, -1.f, -1.f};   // median-3 display filter (rolling)
    int histIdx = 0;                // next write slot — MUST roll, not clamp
    int histLen = 0;
    int missCount = 0;              // consecutive analyses with no pitch
    float onsetEnergy = 0.0f, previousRms = 0.0f, onsetReference = 0.0f;
    int onsetSamples = 0;           // non-overlapping 10 ms envelope windows
    int pluckSamples = -1;          // decimated samples since the latest onset
    int tailSamples = 0;            // debounce short envelope dips
    float pluckPeakRms = 0.0f;
    bool measurementClosed = true, hasMeasurement = false;
    float nsdf[kMaxTau + 2] = {};
    float scratch[kWindow + kMaxTau] = {};   // unwrapped NSDF window
    float acf[kMaxTau + 1] = {};             // vDSP_conv output (all lags)
    double sqPrefix[kWindow + kMaxTau + 1] = {};  // prefix sums of squares
    Biquad lp1, lp2;                // anti-alias front end
    int decimFactor = 1;
    float decimRate = 12000.0f;

    void resetTracking() {
      ringPos = filled = decimPhase = samplesSinceAnalysis = 0;
      lastNote = -1.0f;
      lastCents = 0.0f;
      livePitch = -1.0f; confidence = 0; telemetrySamples = 0;
      histIdx = histLen = missCount = 0;
      onsetEnergy = previousRms = onsetReference = 0.0f;
      onsetSamples = 0;
      pluckSamples = -1;
      tailSamples = 0;
      pluckPeakRms = 0.0f;
      measurementClosed = true;
      hasMeasurement = false;
      lp1.reset();
      lp2.reset();
    }
  } tuner;
  // Short, renewed UI lease: the tone fades out if the UI closes or stops sending.
  double tunerTonePhase = 0.0;
  float tunerToneHz = 440.0f, tunerToneTargetGain = 0.0316228f, tunerToneGain = 0.0f;
  uint32_t tunerToneSamplesLeft = 0;
  NAMRig::Metronome::Engine metronome;

  // Input level meter: raw input peak (dBFS) with fast-attack / ~20 dB/s
  // release ballistics; published to the UI change-gated (>=0.5 dB drift).
  struct Meter {
    float lastDb = -120.0f;
    float sentDb = -999.0f;
  } meter, preAmpMeter, postAmpMeter, outMeter;

  // TRUE oversampling cascades. Each factor is a CHAIN of 2x half-band
  // pairs: 2x = 1 pair, 4x = 2, 8x = 3, 16x = 4, 32x = 5. Every level needs its OWN converter
  // instance — a level's streaming history belongs to that level's rate
  // (sharing one instance across levels corrupts the stream state; that was
  // the 2026-08-29 True-4x/8x bug). osUp[stage][level] / osDown[stage][level];
  // stage 2 (cab .nam) rides the amp's factor, either in the shared serial
  // group or in its own domain when Cab B makes the cabinets parallel.
  // osScratch[st] is the stage's Nx-rate domain buffer; osChain is the
  // base-rate pedal->amp work buffer.
  // Cab WAV IR + EQ stay at the base rate (linear stages cannot alias).
  static constexpr size_t kMaxOsLevels = 5;    // 2x, 4x, 8x, 16x, 32x
  static constexpr int kMaxOsFactor = 1 << kMaxOsLevels;
  std::array<std::array<Up2x, kMaxOsLevels>, kStageCount> osUp;
  std::array<std::array<Down2x, kMaxOsLevels>, kStageCount> osDown;
  std::array<std::vector<float>, kStageCount> osScratch;   // domain buffer A
  std::array<std::vector<float>, kStageCount> osScratch2;  // domain buffer B (ping-pong)
  std::vector<float> osChain;
  uint64_t osTopologySignature = ~uint64_t{0};
  // True domains of the amp's analog-modelled stages when the amp model runs
  // at its native rate: bank 0 in front of the model, bank 1 behind it.
  static constexpr size_t kAnalogBanks = 2;
  std::array<std::array<Up2x, kMaxOsLevels>, kAnalogBanks> analogUp;
  std::array<std::array<Down2x, kMaxOsLevels>, kAnalogBanks> analogDown;
  std::array<std::array<std::vector<float>, 2>, kAnalogBanks> analogScratch;
  std::array<Down2x, kMaxOsLevels> splitSpeakerDown;
  std::vector<float> splitSpeakerScratch, splitSpeakerScratch2, cabBChain;

  // Last-applied mode per stage (models were loaded for this domain). Indices 2
  // (cab) and 3 (cab2) track amp_oversample so both cabinets keep full True oversampling.
  std::array<int, kStageCount> osApplied = {kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8, kOsTrue8};
  // Latest port modes requested by the host. osApplied changes only when the
  // corresponding worker response lands, so an old model is never pushed
  // through a newly-selected rate domain during an asynchronous reload.
  std::array<int, 2> osRequested = {kOsTrue8, kOsTrue8};
  std::array<uint64_t, kStageCount> loadGeneration{};
  // Generation of the last response that was not stale; equal to
  // loadGeneration when no load is in flight for the stage.
  std::array<uint64_t, kStageCount> respondedGeneration{};
  // Native-rate stages: NeuralAudio only rate-adapts WaveNets, so any other
  // architecture (LSTM, ...) runs at its own rate via DOWN -> model -> UP.
  // 0 = the stage's model follows its oversample domain as usual.
  std::array<float, kStageCount> stageNativeRate{};
  // Native-rate output streaming state (see runNativeDomain).
  std::array<std::array<float, 16>, kStageCount> nativeQueue{};
  std::array<size_t, kStageCount> nativeQueued{};
  std::array<uint32_t, kStageCount> nativePadding{};
  std::array<bool, kStageCount> nativePrimed{};
  // Per-stage rational resampling for non-divisible model rates (e.g. 44.1 kHz
  // WaveNet/LSTM models inside 48/96/192 kHz sessions). 11173 = 76 * 147 + 1
  // yields an exact integer 76-frame roundtrip latency in session frames.
  // Handed off via lock-free atomic side-slots so LV2 worker message ABI stays
  // unchanged for external dlopen harnesses.
  static constexpr int kModelRateUp = 147;
  static constexpr int kModelRateDown = 160;
  static constexpr int kModelRateProtoLength = 11173;
  static constexpr double kModelRateStopbandDb = 100.0;
  static constexpr uint32_t kModelRateLatencyFrames = 76u;
  struct StageRateBundle {
    RationalResampler rateIn;
    RationalResampler rateOut;
    double resampledBaseRate = 0.0;
    uint32_t rateLatencyFrames = 0u;
    uint64_t generation = 0u;
  };
  static constexpr size_t kStagedRateSlots = 8;
  static constexpr size_t kRetiredRateSlots = 32;
  std::array<std::array<std::atomic<StageRateBundle*>, kStagedRateSlots>, kStageCount> stagedRateBundles{};
  std::array<std::atomic<StageRateBundle*>, kRetiredRateSlots> retiredRateBundles{};
  std::array<StageRateBundle*, kStageCount> activeRateBundles{};
  std::array<StageRateBundle*, kStageCount> pendingRateBundles{};
  std::array<std::vector<float>, kStageCount> stageRateMidBuf{};
  std::array<std::vector<float>, kStageCount> stageRateOutBuf{};
  std::array<std::array<float, 8>, kStageCount> stageRateQueue{};
  std::array<size_t, kStageCount> stageRateQueued{};

  void retireRateBundle(StageRateBundle* bundle) noexcept {
    if (!bundle) return;
    for (auto& slot : retiredRateBundles) {
      StageRateBundle* expected = nullptr;
      if (slot.compare_exchange_strong(expected, bundle, std::memory_order_acq_rel))
        return;
    }
    // Fallback if all 32 retirement slots are unexpectedly full: avoid leak on teardown.
    delete bundle;
  }

  void drainRetiredRateBundles() noexcept {
    for (auto& slot : retiredRateBundles) {
      delete slot.exchange(nullptr, std::memory_order_acq_rel);
    }
  }
  // Two coherent cabinets add up to +3 dB in the lows under the equal-power
  // blend; this shelf takes that back while both are active.
  Biquad dualCabShelf, dualCabShelfR;
  float smoothedDualCabShelfDb = 0.0f, appliedDualCabShelfDb = 0.0f;
  float smoothedDualCabShelfDbR = 0.0f, appliedDualCabShelfDbR = 0.0f;
  DomeHilbertStereoizer centerStereoizer;
  bool centerBlendRequested = false;
  bool centerBlendApplied = false;
  bool centerBlendLatched = false;
  std::array<bool, kStageCount> irTrimApplied{};
  bool cabIrAutoTrimRequested = false;

  struct PendingSwitch {
    NeuralAudio::NeuralModel* model = nullptr;
    WavIR* ir = nullptr;
    WavIR* irRight = nullptr;
    int oversampleMode = kOsTrue8;
    bool fullRig = false;
    float nativeRate = 0.0f;
    bool trimIrSilence = false;
    bool ready = false;
    char path[MAX_FILE_NAME] = {};
  };
  std::array<PendingSwitch, kStageCount> pendingSwitches{};
  TransitionPhase transitionPhase = TransitionPhase::Steady;
  uint32_t transitionPosition = 0;
  float transitionGain = 1.0f;
  // Stage enables are LATCHED: a toggle rides the same fade-out -> apply ->
  // fade-in path as a model swap, so flipping a stage on/off never puts a
  // waveform discontinuity on the output. appliedEnabled is what process()
  // actually runs; port changes only land at the fade's zero crossing.
  int appliedPedalOrder = 0;
  int desiredPedalOrder = 0;
  std::array<bool, kStageCount> appliedEnabled{true, true, true, false};
  bool enabledLatched = false;
  std::array<bool, kRackCount> requestedRacks{}, appliedRacks{};
  bool racksLatched = false;
  bool rackTransitionActive = false;
  // Per-stage oversample mode (pedal port 20, amp port 21; cab follows amp).
  // 0 = NONE   (no rate adaptation)
  // 4/5/6/7/8 = TRUE 2x/4x/8x/16x/32x (genuine UP -> model@Nx -> DOWN pipeline in this
  //             plugin; the aliasing fix).
  // The stage ports supersede the old global port 19 (kept in the TTL for
  // session-compat; process() ignores it).
  static constexpr int kOsNone = 0, kOsLegacy2 = 1, kOsLegacy4 = 2,
                       kOsLegacy8 = 3, kOsTrue2 = 4, kOsTrue4 = 5, kOsTrue8 = 6,
                       kOsTrue16 = 7, kOsTrue32 = 8;

  static int decodeOversample(float v) {
    const int i = static_cast<int>(v + 0.5f);
    if (i < 0) return kOsNone;
    if (i > kOsTrue32) return kOsTrue32;
    // Legacy oversampling removed: map any legacy mode (1, 2, 3) to True 2x.
    if (i == kOsLegacy2 || i == kOsLegacy4 || i == kOsLegacy8) return kOsTrue2;
    return i;
  }

  int stageOversample(size_t stage) const {
    // stage 0, 4, 5 = pedal/stomp, 1, 2, 3 = amp / cab / cab2.
    const float* port = (stage == 0 || stage >= 4) ? ports.pedal_oversample
                                    : ports.amp_oversample;
    if (!port) return kOsTrue8;     // unconnected host port: the TTL default
    return decodeOversample(*port);
  }

  static int normalizeLoadMode(Stage, int mode) {
    return decodeOversample(static_cast<float>(mode));
  }

  // Both single and parallel .nam cabinets follow amp_oversample so stereo dual-cab
  // blends retain full oversampled bandwidth and phase-locked latency.
  int desiredStageMode(size_t stage) const {
    return stageOversample(stage);
  }

  // Session rate (or stage's rational base rate) over the model's native rate
  // when the stage must run at its native rate: 1 = same rate, 2/4/8 = decimation
  // cascade levels, 0 = the stage follows its oversample domain.
  int nativeDecimation(size_t stage) const {
    const double native = stageNativeRate[stage];
    const double baseRate = activeRateBundles[stage]
        ? activeRateBundles[stage]->resampledBaseRate : sampleRate;
    if (native <= 0.0 || baseRate <= 0.0) return 0;
    const double ratio = baseRate / native;
    for (int decimation : {1, 2, 4, 8})
      if (std::fabs(ratio - decimation) < 1.0e-3) return decimation;
    return 1;
  }

  // Fixed holdback of a DOWN -> UP native-rate cascade in session frames: the
  // largest cumulative deficit of the converters at any block parity, measured
  // impulse-through. The output queue below turns that into an exact delay.
  static constexpr uint32_t nativeLatencyFrames(int decimation) noexcept {
    return decimation == 2 ? 47u : decimation == 4 ? 141u : decimation == 8 ? 329u : 0u;
  }

  // DOWN(decimation) -> body(domain, count, nativeRate) -> UP(decimation) on
  // this stage's converter bank, always writing exactly count frames: the
  // holdback first as silence, then the stream. The cascade emits a count that
  // jitters by up to (decimation - 1) around count on odd block sizes, so a
  // small queue carries the surplus into the next block.
  template <class Body>
  uint32_t runNativeDomain(size_t stage, float* samples, uint32_t count,
                           int decimation, Body&& body,
                           double baseRateOverride = 0.0) noexcept {
    const double baseRate = baseRateOverride > 0.0 ? baseRateOverride : sampleRate;
    const size_t levels = cascadeLevels(decimation);
    float* bufs[2] = {osScratch[stage].data(), osScratch2[stage].data()};
    if (!nativePrimed[stage]) {
      nativePadding[stage] = nativeLatencyFrames(decimation);
      nativeQueued[stage] = 0;
      nativePrimed[stage] = true;
    }
    size_t n = osDown[stage][0].process(samples, count, bufs[0]);
    for (size_t c = 1; c < levels && n > 0; ++c)
      n = osDown[stage][c].process(bufs[(c - 1) % 2], n, bufs[c % 2]);
    float* produced = bufs[(levels - 1) % 2];
    size_t back = 0;
    if (n > 0) {
      body(produced, static_cast<uint32_t>(n), baseRate / decimation);
      back = n;
      for (size_t c = levels; c-- > 0;) {
        float* out = produced == bufs[0] ? bufs[1] : bufs[0];
        back = osUp[stage][c].process(produced, back, out);
        produced = out;
      }
    }
    auto& queue = nativeQueue[stage];
    size_t& queued = nativeQueued[stage];
    const uint32_t pad = std::min(nativePadding[stage], count);
    std::fill(samples, samples + pad, 0.0f);
    nativePadding[stage] -= pad;
    size_t written = pad;
    const size_t fromQueue = std::min<size_t>(queued, count - written);
    std::copy(queue.begin(), queue.begin() + fromQueue, samples + written);
    std::copy(queue.begin() + fromQueue, queue.begin() + queued, queue.begin());
    queued -= fromQueue;
    written += fromQueue;
    const size_t fromProduced = std::min<size_t>(back, count - written);
    std::copy(produced, produced + fromProduced, samples + written);
    written += fromProduced;
    const size_t surplus = std::min(back - fromProduced, queue.size() - queued);
    std::copy(produced + fromProduced, produced + fromProduced + surplus,
              queue.begin() + queued);
    queued += surplus;
    if (written < count) {
      const float fill = written > 0 ? samples[written - 1] : 0.0f;
      std::fill(samples + written, samples + count, fill);
    }
    return count;
  }

  void resetNativeStream(size_t stage) noexcept {
    nativePrimed[stage] = false;
    nativeQueued[stage] = 0;
    nativePadding[stage] = 0;
  }

  void resetRationalStageStream(size_t stage) noexcept {
    if (activeRateBundles[stage]) {
      activeRateBundles[stage]->rateIn.reset();
      activeRateBundles[stage]->rateOut.reset();
    }
    stageRateQueued[stage] = 0;
    stageRateQueue[stage].fill(0.0f);
  }

  template <class Body>
  uint32_t runRationalStageDomain(size_t stage, float* samples, uint32_t count,
                                  Body&& body) noexcept {
    StageRateBundle* bundle = activeRateBundles[stage];
    if (!bundle || count == 0) return count;
    auto& inR = bundle->rateIn;
    auto& outR = bundle->rateOut;
    if (count > inR.maxInput() || count + 16 > stageRateMidBuf[stage].size() ||
        outR.maxOutput(count + 16) > stageRateOutBuf[stage].size())
      return count;
    const size_t m = inR.process(samples, count, stageRateMidBuf[stage].data());
    if (m > 0) {
      body(stageRateMidBuf[stage].data(), static_cast<uint32_t>(m),
           bundle->resampledBaseRate);
    }
    const size_t produced = m > 0
        ? outR.process(stageRateMidBuf[stage].data(), m, stageRateOutBuf[stage].data())
        : 0;
    auto& queue = stageRateQueue[stage];
    size_t& queued = stageRateQueued[stage];
    const size_t fromQueue = std::min<size_t>(queued, count);
    std::copy(queue.begin(), queue.begin() + fromQueue, samples);
    std::copy(queue.begin() + fromQueue, queue.begin() + queued, queue.begin());
    queued -= fromQueue;
    const size_t fromProduced = std::min<size_t>(produced, count - fromQueue);
    std::copy(stageRateOutBuf[stage].begin(),
              stageRateOutBuf[stage].begin() + fromProduced,
              samples + fromQueue);
    const size_t written = fromQueue + fromProduced;
    const size_t surplus = std::min(produced - fromProduced, queue.size() - queued);
    std::copy(stageRateOutBuf[stage].begin() + fromProduced,
              stageRateOutBuf[stage].begin() + fromProduced + surplus,
              queue.begin() + queued);
    queued += surplus;
    if (written < count) {
      const float fill = written > 0 ? samples[written - 1] : 0.0f;
      std::fill(samples + written, samples + count, fill);
    }
    return count;
  }

  // TRUE modes target an ABSOLUTE domain rate pinned to the user's session
  // rate, NOT the incoming rate: the Element host wrapper (Options >
  // Oversampling) feeds the plugin a multiplied stream, and True must not
  // stack on top of it. True Nx means "N x 96 kHz". The pipeline factor is
  // what's still MISSING: factor = base*N / incoming, clamped to >= 1 —
  // if the wrapper already supplied part (or all) of it, the plugin coasts.
  // Legacy tiles are deliberately the exception: dilation is defined by the
  // incoming rate, so the Element menu keeps affecting them (user decision).
  static constexpr double kTrueBaseRate = 96000.0;   // Element session rate

  // Fixed pipeline delay of one True cascade, in base-rate frames,
  // measured impulse-through (block-size independent):
  //   2x = 23, 4x = 35, 8x = 41, 16x = 44, 32x = 45.
  // Summed per active group and reported on the lv2:latency port so the
  // host's delay compensation keeps parallel paths phase-aligned.
  static constexpr uint32_t cascadeLatencyFrames(int factor) noexcept {
    return factor == 2 ? 23u : factor == 4 ? 35u : factor == 8 ? 41u
         : factor == 16 ? 44u : factor == 32 ? 45u : 0u;
  }

  // 0 = not a TRUE mode (base-rate path). Otherwise the pipeline factor for
  // this mode at this incoming rate (1 = coast: wrapper already covers it).
  static int truePipelineFactor(int mode, double incomingRate) {
    if (mode < kOsTrue2) return 0;
    const int n = 1 << (mode - kOsTrue2 + 1);          // 2 / 4 / 8 / 16 / 32
    if (incomingRate <= 0.0) return n;
    const double want = kTrueBaseRate * n / incomingRate;
    // The implementation is a cascade of 2x stages, so never return an
    // unsupported factor such as 3 or 64.
    if (want < 1.5) return 1;
    if (want < 3.0) return 2;
    if (want < 6.0) return 4;
    if (want < 12.0) return 8;
    if (want < 24.0) return 16;
    return 32;
  }

  // Number of 2x pairs in a True cascade of this factor (2 -> 1 ... 32 -> 5).
  static size_t cascadeLevels(int factor) {
    size_t levels = 1;
    while ((2 << levels) <= factor && levels < kMaxOsLevels) ++levels;
    return levels;
  }

  // Re-load all currently-loaded model paths at the new rate domain. Called
  // on the AUDIO thread when the toggle flips (schedules worker loads; the
  // old models keep processing until each swap lands).
  bool desiredAutoTrim() const noexcept {
    const float value = (ports.cab_ir_auto_trim && std::isfinite(*ports.cab_ir_auto_trim))
                            ? *ports.cab_ir_auto_trim
                            : kCabIrAutoTrimDefault;
    return value >= 0.5f;
  }
  void reloadModelsForOversample();
  void reloadWavIrsForTrim();
  void scheduleModelLoad(Stage stage, const char* path, size_t length, int mode);
  void commitPendingSwitches();
  // Enter FadeOut from Steady or mid-FadeIn (gain-continuous); no-op if a
  // fade-out is already running.
  void startTransitionFadeOut();
  void tunerSetRates(double rate);
  void resolveSpeakerProfiles(int& desiredA, int& desiredB) const noexcept;
  PinBands pinBands(PinEqPane pane) const noexcept;
  void processPostChain(float* mono, uint32_t count, bool cabInChain,
                        bool modelProcessed, const bool* desiredEnabled,
                        uint32_t cabBPreparedFrames = 0) noexcept;
  void runModel(size_t stage, NeuralAudio::NeuralModel* model, float* samples,
                size_t count, double domainRate,
                bool upstreamNonlinear = false,
                float* busDbu = nullptr,
                bool hasDownstreamAmp = false) noexcept;
  uint32_t processTrueCab(size_t stage, float* samples, uint32_t count,
                          int factor, double baseRateOverride = 0.0) noexcept;
  // Cab B's .nam model at the session rate or in its native-rate domain.
  void processCabB(float* samples, uint32_t count) noexcept;
  // Extra pipeline frames of each parallel cabinet branch beyond the serial
  // chain (Cab A's own True cascade or native domain, Cab B's native domain).
  void parallelCabExtras(uint32_t& extraA, uint32_t& extraB) const noexcept;
  bool cabUpstreamNonlinearActive = false;
  bool cab2AlignActive = false;
  bool cabAlignActive = false;
  static constexpr size_t stageIndex(Stage stage) {
    return static_cast<size_t>(stage);
  }
};
} // namespace NAMRig
