#include "nam_rig_plugin.h"
#include "cabinet_worker.h"
#include "polyphase_worker.h"

#include <algorithm>
#include <cassert>
#include <cfenv>
#include <cmath>
#include <cstring>
#include <fstream>

#include "dsp_accel.h"

#include <lv2/core/lv2_util.h>
#include "dynamics.h"
#include "ir_normalization.h"
#include "wav_ir.h"

namespace NAMRig {
namespace {
constexpr float kSmoothEpsilon = 0.0001f;

size_t stageIndex(Stage stage) {
  return static_cast<size_t>(stage);
}

bool validStage(Stage stage) {
  return stageIndex(stage) < kStageCount;
}

float portValue(const float* port, float fallback) {
  return port ? *port : fallback;
}

void glideValue(float& value, float target, float coeff, float snap) {
  value += (target - value) * coeff;
  if (std::fabs(target - value) < snap) value = target;
}

void copyCoefficients(Biquad& dst, const Biquad& src) {
  dst.b0 = src.b0; dst.b1 = src.b1; dst.b2 = src.b2;
  dst.a1 = src.a1; dst.a2 = src.a2;
}

void assignCoefficients(Biquad& dst, const PinCoeffs& src) {
  dst.b0 = src.b0; dst.b1 = src.b1; dst.b2 = src.b2;
  dst.a1 = src.a1; dst.a2 = src.a2;
}

constexpr uint32_t kEqChunk = 32;

bool endsWithWav(const char* path) {
  const std::string value(path ? path : "");
  if (value.size() < 4) return false;
  std::string suffix = value.substr(value.size() - 4);
  std::transform(suffix.begin(), suffix.end(), suffix.begin(), ::tolower);
  return suffix == ".wav";
}

bool isFullRigModel(const char* path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return false;
  std::string header(65536, '\0');
  file.read(header.data(), static_cast<std::streamsize>(header.size()));
  header.resize(static_cast<size_t>(file.gcount()));
  return header.find("\"gear_type\":\"amp_cab\"") != std::string::npos ||
         header.find("\"gear_type\": \"amp_cab\"") != std::string::npos ||
         header.find("\"gear_type\":\"full_rig\"") != std::string::npos;
}

// The top-level "architecture" string of a .nam file, or empty when absent.
std::string modelArchitecture(const char* path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  std::string header(65536, '\0');
  file.read(header.data(), static_cast<std::streamsize>(header.size()));
  header.resize(static_cast<size_t>(file.gcount()));
  const size_t key = header.find("\"architecture\"");
  if (key == std::string::npos) return {};
  const size_t colon = header.find(':', key);
  if (colon == std::string::npos) return {};
  const size_t open = header.find('"', colon + 1);
  if (open == std::string::npos) return {};
  const size_t close = header.find('"', open + 1);
  if (close == std::string::npos) return {};
  return header.substr(open + 1, close - open - 1);
}

// NeuralAudio rate-adapts WaveNets (dilation scaling / polyphase) and the
// WaveNet submodels inside an A2 container. Everything else runs at its own
// rate regardless of the loader's external rate.
bool rateAdaptable(const std::string& architecture) {
  return architecture.empty() || architecture == "WaveNet" ||
         architecture == "SlimmableContainer";
}

constexpr double kPi = 3.14159265358979323846;
constexpr float kDualCabShelfHz = 200.0f;
constexpr float kEqQ = 0.7071067811865476f;  // Q = 1/sqrt(2)

// Matched double-precision biquad coefficient setters shared with PinEq/UI.
static void setLowShelf(Biquad& f, float gainDb, float freq, double sampleRate) {
  assignCoefficients(f, pinCoefficients(kPinLowShelf, freq, gainDb, kEqQ, sampleRate));
}

static void setHighShelf(Biquad& f, float gainDb, float freq, double sampleRate) {
  assignCoefficients(f, pinCoefficients(kPinHighShelf, freq, gainDb, kEqQ, sampleRate));
}

static void setPeaking(Biquad& f, float gainDb, float freq, double sampleRate) {
  assignCoefficients(f, pinCoefficients(kPinBell, freq, gainDb, kEqQ, sampleRate));
}
} // namespace

Plugin::Plugin() {
  for (auto& path : modelPaths)
    path.reserve(MAX_FILE_NAME + 1);
}

Plugin::~Plugin() {
  for (auto* model : models)
    delete model;
  for (auto* ir : irs)
    delete ir;
  for (auto* ir : irsRight)
    delete ir;
  for (auto* b : activeRateBundles)
    delete b;
  for (auto* b : pendingRateBundles)
    delete b;
  for (auto& row : stagedRateBundles)
    for (auto& slot : row)
      delete slot.exchange(nullptr, std::memory_order_acq_rel);
  drainRetiredRateBundles();
  for (auto& pending : pendingSwitches) {
    delete pending.model;
    delete pending.ir;
    delete pending.irRight;
  }
}

bool Plugin::initialize(double rate, const LV2_Feature* const* features) noexcept {
  hostSampleRate = rate;
  rate = HostRateAdapter::internalRate(rate);
  sampleRate = rate;
  LV2_Options_Option* options = nullptr;

  for (size_t i = 0; features && features[i]; ++i) {
    if (!std::strcmp(features[i]->URI, LV2_URID__map))
      map = static_cast<LV2_URID_Map*>(features[i]->data);
    else if (!std::strcmp(features[i]->URI, LV2_WORKER__schedule))
      schedule = static_cast<LV2_Worker_Schedule*>(features[i]->data);
    else if (!std::strcmp(features[i]->URI, LV2_LOG__log))
      logger.log = static_cast<LV2_Log_Log*>(features[i]->data);
    else if (!std::strcmp(features[i]->URI, LV2_OPTIONS__options))
      options = static_cast<LV2_Options_Option*>(features[i]->data);
  }

  if (!map || !schedule)
    return false;

  lv2_log_logger_set_map(&logger, map);
  lv2_atom_forge_init(&forge, map);

  uris.atomObject = map->map(map->handle, LV2_ATOM__Object);
  uris.atomInt = map->map(map->handle, LV2_ATOM__Int);
  uris.atomPath = map->map(map->handle, LV2_ATOM__Path);
  uris.atomURID = map->map(map->handle, LV2_ATOM__URID);
  uris.maxBlockLength = map->map(map->handle, LV2_BUF_SIZE__maxBlockLength);
  uris.patchSet = map->map(map->handle, LV2_PATCH__Set);
  uris.patchGet = map->map(map->handle, LV2_PATCH__Get);
  uris.patchProperty = map->map(map->handle, LV2_PATCH__property);
  uris.patchValue = map->map(map->handle, LV2_PATCH__value);
  uris.unitsFrame = map->map(map->handle, LV2_UNITS__frame);
  uris.stagePath[0] = map->map(map->handle, NAM_RIG_PEDAL_URI);
  uris.stagePath[1] = map->map(map->handle, NAM_RIG_AMP_URI);
  uris.stagePath[2] = map->map(map->handle, NAM_RIG_CAB_URI);
  uris.stagePath[3] = map->map(map->handle, NAM_RIG_CAB2_URI);
  uris.atomFloat = map->map(map->handle, LV2_ATOM__Float);
  uris.tunerNote = map->map(map->handle, NAM_RIG_TUNER_NOTE_URI);
  uris.tunerCents = map->map(map->handle, NAM_RIG_TUNER_CENTS_URI);
  uris.tunerLive = map->map(map->handle, NAMRig::Tuning::kLivePitchUri);
  uris.tunerConfidence = map->map(map->handle, NAMRig::Tuning::kConfidenceUri);
  uris.tunerLevel = map->map(map->handle, NAMRig::Tuning::kLevelUri);
  uris.tunerTone = map->map(map->handle, NAMRig::Tuning::kToneUri);
  uris.tunerToneGain = map->map(map->handle, NAMRig::Tuning::kToneGainUri);
  uris.metronomeEnable = map->map(map->handle, NAMRig::Tuning::kMetronomeEnableUri);
  uris.metronomeBpm = map->map(map->handle, NAMRig::Tuning::kMetronomeBpmUri);
  uris.metronomeBeats = map->map(map->handle, NAMRig::Tuning::kMetronomeBeatsUri);
  uris.metronomeSubdivision = map->map(map->handle, NAMRig::Tuning::kMetronomeSubdivisionUri);
  uris.metronomeAccent = map->map(map->handle, NAMRig::Tuning::kMetronomeAccentUri);
  uris.metronomeGain = map->map(map->handle, NAMRig::Tuning::kMetronomeGainUri);
  uris.metronomeBeat = map->map(map->handle, NAMRig::Tuning::kMetronomeBeatUri);
  uris.inputDb = map->map(map->handle, NAM_RIG_INPUT_DB_URI);
  uris.preAmpDb = map->map(map->handle, NAM_RIG_PRE_AMP_DB_URI);
  uris.postAmpDb = map->map(map->handle, NAM_RIG_POST_AMP_DB_URI);
  uris.outputDb = map->map(map->handle, NAM_RIG_OUTPUT_DB_URI);

  uris.stagePath[4] = map->map(map->handle, NAM_RIG_URI "-pedal2-model");
  uris.stagePath[5] = map->map(map->handle, NAM_RIG_URI "-pedal3-model");

  for (auto& loader : loaders) {
    loader.SetExternalSampleRate(static_cast<int>(rate));
    // Slimmable/A2 files contain multiple fidelity tiers. Keep the loader on
    // the full model explicitly rather than depending on a library default.
    loader.SetDefaultQualityScaleFactor(1.0f);
  }
  tunerSetRates(rate);
  trimSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(rate * 0.002));
  dcBlocker.setRate(rate);
  dcBlockerR.setRate(rate);
  for (size_t st = 0; st < kStageCount; ++st) {
    stageDc[st].setRate(rate);
    stageDcRate[st] = rate;
  }
  // Includes the user's 10 ms alignment range plus the short True-Nx
  // converter delay used by a parallel Cab A NAM model.
  cab2Align.initialize(rate, 20.0);
  cabAlign.initialize(rate, 20.0);
  delayFx.initialize(rate);
  reverbFx.initialize(rate);
  palmPocket.prepare(rate);
  dropPitch.prepare(rate);
  centerStereoizer.prepare(rate);
  postCompressor.initialize(rate);
  preCompressor.initialize(rate);
  masterOutput.initialize(rate);

  if (options)
    optionsSet(this, options);

  // Size the oversampler scratch UNCONDITIONALLY: not every host sends the
  // maxBlockLength option, and a null scratch_ would crash on first use.
  // The default (512) is generous for typical blocks; if a host later
  // reports a larger block via optionsSet, it grows.
  EngineMode::commitRequested();
  calibrationDbuRequested = calibrationDbuApplied = EngineMode::inputCalibrationDbu();
  calibrationLatched = true;
  upgradesRequested = upgradesApplied = EngineMode::upgradesMask();
  upgradesLatched = true;
  setMaxBufferSize(static_cast<int>(hostMaxBufferSize));
  return true;
}

void Plugin::setSampleRateAndReload(double rate) noexcept {
  if (rate <= 0.0 || std::fabs(rate - hostSampleRate) < 0.5) return;
  hostSampleRate = rate;
  rate = HostRateAdapter::internalRate(rate);
  sampleRate = rate;
  for (auto& loader : loaders) {
    loader.SetExternalSampleRate(static_cast<int>(rate));
    loader.SetDefaultQualityScaleFactor(1.0f);
  }
  tunerSetRates(rate);
  trimSmoothCoeff = 1.0f - std::exp(-1.0f / static_cast<float>(rate * 0.002));
  dcBlocker.setRate(rate);
  dcBlockerR.setRate(rate);
  for (size_t st = 0; st < kStageCount; ++st) {
    stageDc[st].setRate(rate);
    stageDcRate[st] = rate;
  }
  cab2Align.initialize(rate, 20.0);
  cabAlign.initialize(rate, 20.0);
  delayFx.initialize(rate);
  reverbFx.initialize(rate);
  palmPocket.prepare(rate);
  dropPitch.prepare(rate);
  centerStereoizer.prepare(rate);
  postCompressor.initialize(rate);
  preCompressor.initialize(rate);
  masterOutput.initialize(rate);
  appliedBass = -999.0f;
  appliedMid = -999.0f;
  appliedTreble = -999.0f;
  appliedLowCut = -1.0f;
  appliedHighCut = -1.0f;
  appliedLowCutSlope = -1;
  appliedHighCutSlope = -1;
  osTopologySignature = ~uint64_t{0};
  setMaxBufferSize(static_cast<int>(hostMaxBufferSize));
  for (size_t i = 0; i < kStageCount; ++i) {
    if (!modelPaths[i].empty() && modelPaths[i].size() < MAX_FILE_NAME) {
      scheduleModelLoad(static_cast<Stage>(i), modelPaths[i].c_str(),
                        modelPaths[i].size(), desiredStageMode(i));
    }
  }
}

void Plugin::configureHostRateAdapter() noexcept {
  hostRateAdapted = std::fabs(sampleRate - hostSampleRate) > 0.5;
  adapterQueued = 0;
  if (!hostRateAdapted) return;
  adapterCapacity = std::max<uint32_t>(kAdapterMinCapacity,
                                       static_cast<uint32_t>(std::max(1, hostMaxBufferSize)));
  const size_t internalCapacity = HostRateAdapter::internalFrames(adapterCapacity);
  adapterIn.configure(HostRateAdapter::kUp, HostRateAdapter::kDown,
                      HostRateAdapter::kProtoLength, HostRateAdapter::kStopbandDb,
                      adapterCapacity);
  adapterInput.assign(internalCapacity + 8, 0.0f);
  for (size_t ch = 0; ch < 2; ++ch) {
    adapterOut[ch].configure(HostRateAdapter::kDown, HostRateAdapter::kUp,
                             HostRateAdapter::kProtoLength, HostRateAdapter::kStopbandDb,
                             internalCapacity);
    adapterCore[ch].assign(internalCapacity + 8, 0.0f);
    adapterBack[ch].assign(adapterOut[ch].maxOutput(internalCapacity) + 8, 0.0f);
    adapterQueue[ch].fill(0.0f);
  }
  adapterNotify.assign(16384, 0);
  // The final balance and ceiling act on the session-rate output: the output
  // converter reconstructs peaks between limited samples and keeps history.
  masterOutput.initialize(hostSampleRate);
}

void Plugin::setMaxBufferSize(int size) noexcept {
  hostMaxBufferSize = size;
  if (std::fabs(sampleRate - hostSampleRate) > 0.5)
    size = static_cast<int>(HostRateAdapter::internalFrames(static_cast<size_t>(std::max(1, size))));
  maxBufferSize = size;
  configureHostRateAdapter();
  for (auto& loader : loaders)
    loader.SetDefaultMaxAudioBufferSize(size);
  // Per-stage, per-level converter sizing. Level L of a True-2^(L+1) cascade
  // feeds Up2x[L] at most 2^L * size samples and Down2x[L] at most 2^(L+1) * size
  // samples (e.g. level 0: 1x->2x / 2x->1x ... level 4: 16x->32x / 32x->16x).
  // Native-rate decimation uses at most 1x on Down2x[0] and <=1x on higher levels,
  // which fits comfortably inside these bounds. Sizing each level to its own
  // worst-case rate keeps mode switches allocation-free without inflating RAM.
  const size_t safeSize = static_cast<size_t>(std::max(1, size));
  const size_t maxDomainSamples = static_cast<size_t>(kMaxOsFactor) * safeSize;
  for (size_t st = 0; st < kStageCount; ++st) {
    for (size_t lvl = 0; lvl < kMaxOsLevels; ++lvl) {
      osUp[st][lvl].setMaxBlockSize((size_t{1} << lvl) * safeSize + 16);
      osDown[st][lvl].setMaxBlockSize((size_t{2} << lvl) * safeSize + 16);
      osUp[st][lvl].reset();
      osDown[st][lvl].reset();
    }
    osScratch[st].assign(maxDomainSamples + 64, 0.0f);
    osScratch2[st].assign(maxDomainSamples + 64, 0.0f);
    stageRateMidBuf[st].assign(safeSize + 64, 0.0f);
    stageRateOutBuf[st].assign(safeSize * 2 + 64, 0.0f);
    resetNativeStream(st);
    resetRationalStageStream(st);
  }
  for (size_t bank = 0; bank < kAnalogBanks; ++bank) {
    for (size_t lvl = 0; lvl < kMaxOsLevels; ++lvl) {
      analogUp[bank][lvl].setMaxBlockSize((size_t{1} << lvl) * safeSize + 16);
      analogDown[bank][lvl].setMaxBlockSize((size_t{2} << lvl) * safeSize + 16);
      analogUp[bank][lvl].reset();
      analogDown[bank][lvl].reset();
    }
    for (auto& scratch : analogScratch[bank])
      scratch.assign(maxDomainSamples + 64, 0.0f);
  }
  for (size_t lvl = 0; lvl < kMaxOsLevels; ++lvl) {
    splitSpeakerDown[lvl].setMaxBlockSize((size_t{2} << lvl) * safeSize + 16);
    splitSpeakerDown[lvl].reset();
  }
  splitSpeakerScratch.assign(maxDomainSamples + 64, 0.0f);
  splitSpeakerScratch2.assign(maxDomainSamples + 64, 0.0f);
  osChain.assign(maxDomainSamples + 64, 0.0f);
  const size_t post = safeSize;
  postL.assign(post, 0.0f);
  postR.assign(post, 0.0f);
  preCab.assign(post, 0.0f);
  cabBL.assign(post, 0.0f);
  cabBR.assign(post, 0.0f);
  cabBChain.assign(post, 0.0f);
}

void Plugin::applyUpgradeTransitions(uint32_t diff, bool& shelfSnapNeeded) noexcept {
  if ((diff & EngineMode::kUpgradeSpaceReverbAndRoom) != 0u) {
    reverbFx.reset();
  }
  if ((diff & EngineMode::kUpgradeCompressors) != 0u) {
    preCompressor.reset();
    postCompressor.reset();
  }
  if ((diff & EngineMode::kUpgradeAnalogStages) != 0u) {
    palmPocket.reset();
  }
  if ((diff & EngineMode::kUpgradeCabMasterAndDither) != 0u) {
    shelfSnapNeeded = true;
    masterOutput.initialize(hostRateAdapted ? hostSampleRate : sampleRate);
  }
}

LV2_Worker_Status Plugin::work(LV2_Handle instance,
                               LV2_Worker_Respond_Function respond,
                               LV2_Worker_Respond_Handle handle,
                               uint32_t size,
                               const void* data) {
  if (!instance || !data || size < sizeof(LV2WorkType))
    return LV2_WORKER_ERR_UNKNOWN;

  auto* rig = static_cast<Plugin*>(instance);
  const auto type = *static_cast<const LV2WorkType*>(data);

  if (type == kWorkTypeFree) {
    if (size < sizeof(LV2FreeModelMsg)) return LV2_WORKER_ERR_UNKNOWN;
    const auto* message = static_cast<const LV2FreeModelMsg*>(data);
    delete message->model;
    delete message->ir;
    delete message->irRight;
    rig->drainRetiredRateBundles();
    return LV2_WORKER_SUCCESS;
  }

  if (type != kWorkTypeLoad || size < sizeof(LV2LoadModelMsg))
    return LV2_WORKER_ERR_UNKNOWN;

  const auto* message = static_cast<const LV2LoadModelMsg*>(data);
  if (!validStage(message->stage))
    return LV2_WORKER_ERR_UNKNOWN;

  rig->drainRetiredRateBundles();
  LV2SwitchModelMsg response{kWorkTypeSwitch, message->stage,
                             message->oversampleMode, message->generation,
                             {}, nullptr, nullptr, nullptr, false, 0.0f,
                             message->trimIrSilence};
  StageRateBundle* loadedRateBundle = nullptr;
  const size_t length = strnlen(message->path, MAX_FILE_NAME);
  const int requestedMode = Plugin::normalizeLoadMode(message->stage,
                                                      message->oversampleMode);

  try {
    if (length > 0 && length < MAX_FILE_NAME) {
      if ((message->stage == Stage::Cab || message->stage == Stage::Cab2) &&
          endsWithWav(message->path)) {
        const unsigned channels = WavIR::channelCount(message->path);
        const bool trimIr = message->trimIrSilence;
        if (channels >= 2) {
          auto stereo = WavIR::loadStereo(message->path, rig->sampleRate,
                                          rig->maxBufferSize, trimIr);
          response.ir = stereo.left.release();
          response.irRight = stereo.right.release();
        } else {
          response.ir = WavIR::load(message->path, rig->sampleRate,
                                    rig->maxBufferSize, -1, trimIr).release();
        }
      } else {
        const int sessionRate = static_cast<int>(rig->sampleRate);
        const int mode = requestedMode;
        const int pipelineFactor = Plugin::truePipelineFactor(mode, rig->sampleRate);
        const int modelRate = mode == Plugin::kOsNone ? 48000
                              : pipelineFactor > 0 ? static_cast<int>(
                                    std::lround(rig->sampleRate * pipelineFactor))
                                                   : sessionRate;
        auto& loader = rig->loaders[stageIndex(message->stage)];
        loader.SetExternalSampleRate(modelRate);
        loader.SetPolyphaseRecurrent(pipelineFactor > 0);
        response.model = loader.CreateFromFile(message->path);
        loader.SetPolyphaseRecurrent(false);
        loader.SetExternalSampleRate(sessionRate);
        if (response.model) {
          // Tier 1.1: If the loaded model's native rate does not evenly divide
          // the target domain rate (e.g. a 44.1 kHz WaveNet/LSTM capture in a
          // 48/96/192 kHz internal session), wrap this stage in a 147/160
          // rational resampler and reload at the exact divisible 44.1k multiple.
          const std::string architecture = modelArchitecture(message->path);
          const double curDomainRate = mode == Plugin::kOsNone ? 48000.0
              : (pipelineFactor > 0 ? rig->sampleRate * pipelineFactor : rig->sampleRate);
          const double nativeModelRate = response.model->GetSampleRate();
          auto is48kFamily = [](double r) {
            for (double m : {1.0, 2.0, 4.0})
              if (std::fabs(r - 48000.0 * m) < 1.0) return true;
            return false;
          };
          auto is44kFamily = [](double r) {
            for (double m : {1.0, 2.0, 4.0})
              if (std::fabs(r - 44100.0 * m) < 1.0) return true;
            return false;
          };
          if (nativeModelRate > 0.0 &&
              std::fmod(curDomainRate, nativeModelRate) > 1.0e-6 &&
              is48kFamily(rig->sampleRate) && is44kFamily(nativeModelRate)) {
            const double resampledBase = rig->sampleRate *
                static_cast<double>(Plugin::kModelRateUp) /
                static_cast<double>(Plugin::kModelRateDown);
            const double targetDomainDouble = (mode == Plugin::kOsNone) ? resampledBase
                : (pipelineFactor > 0 ? resampledBase * pipelineFactor : resampledBase);
            if (std::fmod(targetDomainDouble, nativeModelRate) <= 1.0e-6) {
              const int targetDomainInt = static_cast<int>(std::lround(targetDomainDouble));
              loader.SetExternalSampleRate(targetDomainInt);
              loader.SetPolyphaseRecurrent(pipelineFactor > 0);
              NeuralAudio::NeuralModel* resampledModel = loader.CreateFromFile(message->path);
              loader.SetPolyphaseRecurrent(false);
              loader.SetExternalSampleRate(sessionRate);
              if (resampledModel) {
                delete response.model;
                response.model = resampledModel;
                const size_t maxResampInput = std::max<size_t>(
                    8192u, static_cast<size_t>(std::max(1, rig->maxBufferSize)));
                loadedRateBundle = new StageRateBundle();
                loadedRateBundle->rateIn.configure(Plugin::kModelRateUp, Plugin::kModelRateDown,
                                                   Plugin::kModelRateProtoLength,
                                                   Plugin::kModelRateStopbandDb, maxResampInput);
                loadedRateBundle->rateOut.configure(Plugin::kModelRateDown, Plugin::kModelRateUp,
                                                    Plugin::kModelRateProtoLength,
                                                    Plugin::kModelRateStopbandDb, maxResampInput);
                loadedRateBundle->resampledBaseRate = resampledBase;
                loadedRateBundle->rateLatencyFrames = Plugin::kModelRateLatencyFrames;
                loadedRateBundle->generation = message->generation;
                lv2_log_note(&rig->logger,
                             "Model '%s' (%.0f Hz) resampled via 147/160 rational domain "
                             "(base %.0f Hz, domain %.0f Hz).\n",
                             message->path, nativeModelRate, resampledBase, targetDomainDouble);
              }
            }
          }

          response.model->SetMaxAudioBufferSize(kMaxOsFactor * rig->maxBufferSize);
          // Maximum-sound policy: always select the full A2/Slimmable tier.
          response.model->SetQualityScaleFactor(1.0f);
          const bool phaseSplit =
              dynamic_cast<NeuralAudio::PolyphaseModel*>(response.model) != nullptr;
          if (mode != Plugin::kOsNone && !rateAdaptable(architecture) && !phaseSplit) {
            response.nativeRate = response.model->GetSampleRate();
            lv2_log_note(&rig->logger,
                         "Model '%s' (%s) is not rate-adaptable; it runs at its "
                         "native %.0f Hz inside a resampled domain.\n",
                         message->path, architecture.c_str(), response.nativeRate);
          }
        }
        if (mode == Plugin::kOsNone && !loadedRateBundle)
          lv2_log_warning(&rig->logger,
                          "Oversampling NONE: model '%s' runs without rate "
                          "adaptation — a non-48k model at this session rate will "
                          "sound detuned.\n",
                          message->path);
      }
      if (message->stage == Stage::Amp)
        response.fullRig = isFullRigModel(message->path);
      if (response.model || response.ir)
        std::memcpy(response.path, message->path, length + 1);
      // NeuralAudio "oversampling" is dilation scaling: it only adapts the
      // model to the host rate when hostRate % modelRate == 0. Otherwise the
      // model runs at the wrong rate (detuned/wrong tone) — silently. Warn.
      if (response.model && response.nativeRate <= 0.0f) {
        const int stageMode = requestedMode;
        const int pipelineFactor2 = Plugin::truePipelineFactor(stageMode,
                                                                rig->sampleRate);
        const double baseRateForCheck = loadedRateBundle
            ? loadedRateBundle->resampledBaseRate : rig->sampleRate;
        const double domainRate = stageMode == Plugin::kOsNone
            ? (loadedRateBundle ? baseRateForCheck : 48000.0)
            : pipelineFactor2 > 0
                  ? baseRateForCheck * pipelineFactor2
                  : baseRateForCheck;
        const double modelRate = response.model->GetSampleRate();
        if (modelRate > 0.0 && std::fmod(domainRate, modelRate) > 1e-6)
          lv2_log_warning(&rig->logger,
                          "Model rate %.0f Hz does not evenly divide processing rate %.0f Hz — "
                          "it will run at the wrong rate (detuned). Model: '%s'\n",
                          modelRate, domainRate, message->path);
      }
    }
  } catch (...) {
    delete response.model;
    delete response.ir;
    delete response.irRight;
    delete loadedRateBundle;
    response.model = nullptr;
    response.ir = nullptr;
    response.irRight = nullptr;
    loadedRateBundle = nullptr;
  }

  // Publish any rate bundle in the stage's lock-free slot before respond() hands
  // the fixed-ABI LV2SwitchModelMsg to workResponse().
  {
    const size_t st = stageIndex(message->stage);
    const size_t slot = static_cast<size_t>(message->generation & (kStagedRateSlots - 1));
    StageRateBundle* prev = rig->stagedRateBundles[st][slot].exchange(
        loadedRateBundle, std::memory_order_acq_rel);
    delete prev;
  }

  if (!response.model && !response.ir && length > 0)
    lv2_log_error(&rig->logger, "Unable to load rig model: '%s'\n", message->path);

  respond(handle, sizeof(response), &response);
  return LV2_WORKER_SUCCESS;
}

LV2_Worker_Status Plugin::workResponse(LV2_Handle instance, uint32_t size, const void* data) {
  if (!instance || !data || size < sizeof(LV2SwitchModelMsg))
    return LV2_WORKER_ERR_UNKNOWN;

  const auto* message = static_cast<const LV2SwitchModelMsg*>(data);
  if (message->type != kWorkTypeSwitch || !validStage(message->stage))
    return LV2_WORKER_ERR_UNKNOWN;

  auto* rig = static_cast<Plugin*>(instance);
  const size_t index = stageIndex(message->stage);
  const size_t rateSlot = static_cast<size_t>(message->generation & (kStagedRateSlots - 1));
  StageRateBundle* bundle = rig->stagedRateBundles[index][rateSlot].exchange(
      nullptr, std::memory_order_acq_rel);
  if (bundle && bundle->generation != message->generation) {
    rig->retireRateBundle(bundle);
    bundle = nullptr;
  }

  if (message->generation != rig->loadGeneration[index]) {
    // A newer path or oversampling request superseded this load while it was
    // running. Dispose of the stale result on the worker thread.
    rig->retireRateBundle(bundle);
    LV2FreeModelMsg stale{kWorkTypeFree, message->model, message->ir, message->irRight};
    rig->schedule->schedule_work(rig->schedule->handle, sizeof(stale), &stale);
    return LV2_WORKER_SUCCESS;
  }
  rig->respondedGeneration[index] = message->generation;
  const int desiredMode = Plugin::normalizeLoadMode(
      message->stage, rig->desiredStageMode(index));
  const int responseMode = Plugin::normalizeLoadMode(message->stage,
                                                     message->oversampleMode);
  const bool desiredTrim = rig->desiredAutoTrim();
  if ((message->model && responseMode != desiredMode) ||
      (message->ir && message->trimIrSilence != desiredTrim)) {
    // The mode or IR auto-trim changed while a load was in flight. Reuse the
    // completed response's path and load it for the latest settings.
    const size_t length = strnlen(message->path, MAX_FILE_NAME);
    if (length > 0 && length < MAX_FILE_NAME) {
      rig->retireRateBundle(bundle);
      rig->scheduleModelLoad(message->stage, message->path, length, desiredMode);
      LV2FreeModelMsg stale{kWorkTypeFree, message->model, message->ir, message->irRight};
      rig->schedule->schedule_work(rig->schedule->handle, sizeof(stale), &stale);
      return LV2_WORKER_SUCCESS;
    }
  }
  auto& pending = rig->pendingSwitches[index];
  if (pending.ready) {
    rig->retireRateBundle(rig->pendingRateBundles[index]);
    rig->pendingRateBundles[index] = nullptr;
    LV2FreeModelMsg superseded{kWorkTypeFree, pending.model, pending.ir, pending.irRight};
    rig->schedule->schedule_work(rig->schedule->handle,
                                 sizeof(superseded), &superseded);
  }
  pending.model = message->model;
  pending.ir = message->ir;
  pending.irRight = message->irRight;
  rig->pendingRateBundles[index] = bundle;
  pending.oversampleMode = message->model ? responseMode : desiredMode;
  pending.fullRig = message->fullRig;
  pending.nativeRate = message->nativeRate;
  pending.trimIrSilence = message->trimIrSilence;
  std::memcpy(pending.path, message->path, MAX_FILE_NAME);
  pending.ready = true;

  // Fade the current chain to zero before changing model pointers or rate
  // domains, then fade the new chain in. This avoids discontinuities without
  // running two heavyweight recurrent model graphs in parallel.
  rig->startTransitionFadeOut();
  return LV2_WORKER_SUCCESS;
}

void Plugin::tunerSetRates(double rate) {
  tunerToneSamplesLeft = 0; tunerToneGain = 0; tunerTonePhase = 0;
  metronome.reset(rate);
  tuner.decimFactor = std::max(1, (int)std::lround(rate / 12000.0));
  const double dr = rate / tuner.decimFactor;
  tuner.decimRate = (float)dr;
  // Two cascaded RBJ lowpass sections (Q=0.707), cutoff at 0.45 x the
  // decimated Nyquist — clean anti-alias for the decimator in the sampleRate domain.
  const double fc = 0.45 * dr / 2.0;
  const double w0 = 2.0 * 3.14159265358979323846 * fc / rate;
  const double cosw = std::cos(w0);
  const double alpha = std::sin(w0) / (2.0 * 0.7071);
  const double a0 = 1.0 + alpha;
  tuner.lp1.b0 = (float)((1.0 - cosw) / 2.0 / a0);
  tuner.lp1.b1 = (float)((1.0 - cosw) / a0);
  tuner.lp1.b2 = (float)((1.0 - cosw) / 2.0 / a0);
  tuner.lp1.a1 = (float)(-2.0 * cosw / a0);
  tuner.lp1.a2 = (float)((1.0 - alpha) / a0);
  tuner.lp2 = tuner.lp1;
  tuner.resetTracking();
}

void Plugin::process(uint32_t sampleCount, uint64_t deadlineTicks) noexcept {
  if (!hostRateAdapted || !ports.control || !ports.notify || !ports.audio_in ||
      !ports.audio_out || !ports.audio_out_r) {
    processCore(sampleCount, deadlineTicks);
    return;
  }

  // The rig runs at sampleRate. Convert the session input to that rate, run
  // the rig on private buffers, and convert both outputs back. The converters
  // emit at least as many session frames as they consume, so a short queue
  // carries the surplus and the path is an exact delay at every block size.
  const float* hostIn = ports.audio_in;
  float* hostOut[2] = {ports.audio_out, ports.audio_out_r};
  const LV2_Atom_Sequence* hostControl = ports.control;
  LV2_Atom_Sequence* hostNotify = ports.notify;
  const uint32_t notifyType = hostNotify->atom.type;
  const float previousLatency = ports.latency ? *ports.latency : 0.0f;
  if (ports.latency) *ports.latency = -1.0f;

  uint32_t done = 0;
  do {
    const uint32_t n = std::min(adapterCapacity, sampleCount - done);
    const size_t m = adapterIn.process(hostIn + done, n, adapterInput.data());
    std::fill(adapterCore[0].begin(), adapterCore[0].begin() + m, 0.0f);
    std::fill(adapterCore[1].begin(), adapterCore[1].begin() + m, 0.0f);
    ports.audio_in = adapterInput.data();
    ports.audio_out = adapterCore[0].data();
    ports.audio_out_r = adapterCore[1].data();
    if (done > 0) {
      // Events and notifications belong to the first pass of a host block.
      adapterEmptyControl.atom.type = hostControl->atom.type;
      adapterEmptyControl.atom.size = sizeof(LV2_Atom_Sequence_Body);
      adapterEmptyControl.body = hostControl->body;
      ports.control = &adapterEmptyControl;
      auto* scratch = reinterpret_cast<LV2_Atom_Sequence*>(adapterNotify.data());
      scratch->atom.type = notifyType;
      scratch->atom.size = static_cast<uint32_t>(adapterNotify.size() - sizeof(LV2_Atom));
      ports.notify = scratch;
    }
    processCore(static_cast<uint32_t>(m), deadlineTicks);
    ports.audio_in = hostIn;
    ports.audio_out = hostOut[0];
    ports.audio_out_r = hostOut[1];
    ports.control = hostControl;
    ports.notify = hostNotify;

    size_t produced = 0;
    for (size_t ch = 0; ch < 2; ++ch)
      produced = adapterOut[ch].process(adapterCore[ch].data(), m, adapterBack[ch].data());
    const size_t fromQueue = std::min<size_t>(adapterQueued, n);
    const size_t fromProduced = std::min<size_t>(produced, n - fromQueue);
    const size_t surplus = std::min(produced - fromProduced,
                                    kAdapterQueue - (adapterQueued - fromQueue));
    for (size_t ch = 0; ch < 2; ++ch) {
      float* out = hostOut[ch] + done;
      auto& queue = adapterQueue[ch];
      std::copy(queue.begin(), queue.begin() + fromQueue, out);
      std::copy(queue.begin() + fromQueue, queue.begin() + adapterQueued, queue.begin());
      std::copy(adapterBack[ch].begin(), adapterBack[ch].begin() + fromProduced, out + fromQueue);
      std::copy(adapterBack[ch].begin() + fromProduced,
                adapterBack[ch].begin() + fromProduced + surplus,
                queue.begin() + (adapterQueued - fromQueue));
      const size_t written = fromQueue + fromProduced;
      const float fill = written > 0 ? out[written - 1] : 0.0f;
      std::fill(out + written, out + n, fill);
    }
    adapterQueued = adapterQueued - fromQueue + surplus;
    const float reduction = masterOutput.process(
        hostOut[0] + done, hostOut[1] + done, n,
        portValue(ports.output_ceiling, 0.0f), portValue(ports.output_balance, 0.0f),
        (upgradesApplied & EngineMode::kUpgradeCabMasterAndDither) != 0u);
    if (ports.output_reduction) *ports.output_reduction = reduction;
    done += n;
  } while (done < sampleCount);

  if (ports.latency) {
    const float internal = *ports.latency;
    *ports.latency = internal < 0.0f
        ? previousLatency
        : static_cast<float>(std::lround(internal * hostSampleRate / sampleRate) +
                             HostRateAdapter::kLatencyFrames);
  }
}

void Plugin::processCore(uint32_t sampleCount, uint64_t deadlineTicks) noexcept {
  cabinetDeadlineTicks = deadlineTicks;
  if (!ports.control || !ports.notify || !ports.audio_in || !ports.audio_out ||
      !ports.audio_out_r || !ports.stereo_width || !ports.room ||
      !ports.presence || !ports.depth || !ports.sag || !ports.bias ||
      !ports.negative_feedback || !ports.bright || !ports.input_eq || !ports.master ||
      !ports.speaker_profile || !ports.speaker_drive || !ports.speaker_compression ||
      !ports.speaker_thump || !ports.speaker_resonance ||
      !ports.input_level || !ports.output_level ||
      !ports.pedal_enabled || !ports.amp_enabled || !ports.cab_enabled || !ports.auto_cab ||
      !ports.tuner_enable || !ports.tuner_note || !ports.tuner_cents ||
      !ports.pedal_oversample || !ports.amp_oversample || !ports.amp_drive ||
      !ports.gate_release || !ports.ir_normalization || !ports.cab_level ||
      !ports.cab_low_cut || !ports.cab_high_cut || !ports.compressor)
    return;
  // NOTE: ports.oversample_mode_legacy (port 19) is intentionally unused —
  // the per-stage ports 20/21 supersede it. It exists only for positional
  // alignment (see the header comment) and session-compat in the TTL.

  blockRounding = std::fegetround();
  rateCache.configure(sampleRate, blockRounding);

  lv2_atom_forge_set_buffer(&forge, reinterpret_cast<uint8_t*>(ports.notify), ports.notify->atom.size);
  lv2_atom_forge_sequence_head(&forge, &sequenceFrame, uris.unitsFrame);

  for (size_t i = 0; i < kStageCount; ++i) {
    if (notifyPending[i]) {
      writePath(static_cast<Stage>(i));
      notifyPending[i] = false;
    }
    // quality_scale port is fixed at 1.0 — never touch the loaders' quality
    // (NeuralAudio's DEFAULT_QUALITY_SCALE of 1.0 = full quality at all times).
  }

  LV2_ATOM_SEQUENCE_FOREACH(ports.control, event) {
    if (event->body.type != uris.atomObject)
      continue;
    const auto* object = reinterpret_cast<const LV2_Atom_Object*>(&event->body);
    if (object->body.otype == uris.patchGet) {
      writeAllPaths();
      continue;
    }
    if (object->body.otype != uris.patchSet)
      continue;

    const LV2_Atom* property = nullptr;
    const LV2_Atom* path = nullptr;
    lv2_atom_object_get(object,
                        uris.patchProperty, &property,
                        uris.patchValue, &path,
                        0);
    if (!property || property->type != uris.atomURID || !path) continue;
    const LV2_URID propertyId = reinterpret_cast<const LV2_Atom_URID*>(property)->body;
    if (path->type == uris.atomFloat && path->size == sizeof(float)) {
      const float value = reinterpret_cast<const LV2_Atom_Float*>(path)->body;
      if (!std::isfinite(value)) continue;
      if (propertyId == uris.tunerTone) {
        if (value == 0) tunerToneSamplesLeft = 0;
        else if (value >= 30 && value <= 2000) {
          tunerToneHz = value;
          tunerToneSamplesLeft = (uint32_t)(sampleRate * .75);
        }
      } else if (propertyId == uris.tunerToneGain && value >= 0 && value <= .2512f) {
        tunerToneTargetGain = value;
      } else if (propertyId == uris.metronomeEnable) {
        metronome.setEnabled(value >= 0.5f);
      } else if (propertyId == uris.metronomeBpm) {
        metronome.setBpm(value);
      } else if (propertyId == uris.metronomeBeats) {
        metronome.setBeatsPerBar((int)std::lround(value));
      } else if (propertyId == uris.metronomeSubdivision) {
        metronome.setSubdivision((int)std::lround(value));
      } else if (propertyId == uris.metronomeAccent) {
        metronome.setAccent(value >= 0.5f);
      } else if (propertyId == uris.metronomeGain && value >= 0 && value <= NAMRig::Metronome::kMaxGain) {
        metronome.setTargetGain(value);
      }
      continue;
    }
    if (path->type != uris.atomPath || path->size == 0 || path->size >= MAX_FILE_NAME) continue;
    for (size_t i = 0; i < kStageCount; ++i) {
      if (propertyId == uris.stagePath[i]) {
        const Stage stage = static_cast<Stage>(i);
        const int mode = desiredStageMode(i);
        const char* p = reinterpret_cast<const char*>(path + 1);
        const size_t len = strnlen(p, path->size);
        if (len < path->size) {
          scheduleModelLoad(stage, p, len, mode);
        }
        break;
      }
    }
  }

  // ---- Input level meter (raw input, before any processing) ----
  // Peak over the block, converted to dBFS, smoothed with a fast-attack /
  // slow-decay ballistics so the meter reads like hardware. Published as a
  // change-gated patch:Set atom (same channel as the tuner) — the UI can
  // show it without the host polling anything.
  {
    float blockPeak = 0.0f;
    for (uint32_t i = 0; i < sampleCount; ++i) {
      const float a = std::fabs(ports.audio_in[i]);
      if (a > blockPeak) blockPeak = a;
    }
    const float blockDb = blockPeak > 1e-9f ? 20.0f * std::log10(blockPeak) : -120.0f;
    // Attack: jump up immediately. Release: fall ~20 dB/s (per-block decay
    // scaled by block duration).
    const float releasePerBlock = 20.0f * (float)sampleCount / (float)sampleRate;
    if (blockDb > meter.lastDb)
      meter.lastDb = blockDb;
    else
      meter.lastDb = std::max(blockDb, meter.lastDb - releasePerBlock);
    // Change-gate: on attack, publish quickly (>=0.25 dB rise, or >=0.1 dB if hot/near clipping > -3 dB)
    // so transient peaks are immediately received by the UI; on decay, publish on >=0.5 dB drift.
    const bool isAttack = meter.lastDb > meter.sentDb;
    const float threshold = (isAttack && meter.lastDb > -3.0f) ? 0.1f
                          : isAttack ? 0.25f : 0.5f;
    if (std::fabs(meter.lastDb - meter.sentDb) >= threshold) {
      meter.sentDb = meter.lastDb;
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.inputDb);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, meter.lastDb);
      lv2_atom_forge_pop(&forge, &frame);
    }
  }

  // ---- Tuner (raw input tap — runs BEFORE gate/trim/stages/EQ) ----
  // Only active while tuner_enable is on. Low-pass + decimate the dry input
  // into a ring buffer, then run McLeod Pitch Method (NSDF) for a robust f0.
  // Results publish on the tuner_note/tuner_cents output ports and as
  // change-gated patch:Set atoms for the UI.
  {
    const bool tunerOn = *ports.tuner_enable >= 0.5f;
    if (!tunerOn) tunerToneSamplesLeft = 0;
    if (!tunerOn && tuner.wasEnabled) tuner.resetTracking();
    tuner.wasEnabled = tunerOn;
    if (tunerOn) {
      const int onsetWindow = std::max(1, (int)std::lround(tuner.decimRate * 0.010f));
      const int attackEnd = (int)std::lround(tuner.decimRate * 0.300f);
      const int sustainStart = attackEnd + Tuner::kWindow + Tuner::kSettleLag;
      const int sustainEnd = (int)std::lround(tuner.decimRate * 1.000f);
      const int tailHold = (int)std::lround(tuner.decimRate * 0.040f);
      for (uint32_t i = 0; i < sampleCount; ++i) {
        const float x = tuner.lp2.process(tuner.lp1.process(ports.audio_in[i]));
        if (++tuner.decimPhase >= tuner.decimFactor) {
          tuner.decimPhase = 0;
          tuner.ring[(size_t)tuner.ringPos] = x;
          tuner.ringPos = (tuner.ringPos + 1) % Tuner::kBuf;
          if (tuner.filled < Tuner::kBuf) ++tuner.filled;
          if (tuner.pluckSamples >= 0 && tuner.pluckSamples < sustainEnd) ++tuner.pluckSamples;
          tuner.onsetEnergy += x * x;
          if (++tuner.onsetSamples >= onsetWindow) {
            const float onsetRms = std::sqrt(tuner.onsetEnergy / tuner.onsetSamples);
            // A low string's period exceeds the 10 ms envelope window. Use a
            // peak envelope with a 60 ms release so phase troughs are not plucks.
            const float priorEnvelope = tuner.onsetReference;
            tuner.onsetReference = std::max(onsetRms, priorEnvelope *
                std::exp(-(float)onsetWindow / (tuner.decimRate * .060f)));
            // Measure each pluck's early sustain, not its sharp attack or
            // fading tail. Keep the previous accepted result between plucks.
            if ((onsetRms > 0.006f && onsetRms > 2.0f * priorEnvelope) ||
                (tuner.pluckSamples < 0 && onsetRms >= 0.003f)) {
              tuner.pluckSamples = 0;
              tuner.pluckPeakRms = onsetRms;
              tuner.measurementClosed = false;
              tuner.livePitch = -1; tuner.confidence = 0;
              tuner.hasMeasurement = false;
              tuner.tailSamples = 0;
              tuner.histLen = tuner.histIdx = 0;
              tuner.missCount = 0;
            }
            if (tuner.pluckSamples >= 0) {
              if (tuner.pluckSamples < attackEnd / 3)
                tuner.pluckPeakRms = std::max(tuner.pluckPeakRms, onsetRms);
              else {
                tuner.tailSamples = onsetRms < 0.25f * tuner.pluckPeakRms
                    ? std::min(tuner.tailSamples + onsetWindow, tailHold) : 0;
                if (tuner.pluckSamples >= sustainEnd || tuner.tailSamples >= tailHold)
                  tuner.measurementClosed = true;
              }
            }
            tuner.previousRms = onsetRms;
            tuner.onsetEnergy = 0.0f;
            tuner.onsetSamples = 0;
          }
        }
      }
      // Analyze on a ~30 ms hop (rounded up to the next block boundary)
      // as soon as the ring holds one window+lag span (no full-ring wait).
      const int span = Tuner::kWindow + Tuner::kMaxTau;
      const int hop = (int)(sampleRate * 0.030);
      tuner.samplesSinceAnalysis += (int)sampleCount;
      // Live telemetry follows the whole pluck. The accepted readout below
      // still waits for the early sustain, independently of the live trace.
      if (tuner.samplesSinceAnalysis >= hop && tuner.filled >= span) {
        const float elapsed = (float)(tuner.samplesSinceAnalysis / sampleRate);
        tuner.samplesSinceAnalysis = 0;
        // Unwrap the most recent window (+ max lag) into linear scratch.
        float* win = tuner.scratch;
        const int start = (tuner.ringPos - span + 2 * Tuner::kBuf) % Tuner::kBuf;
        for (int i = 0; i < span; ++i)
          win[i] = tuner.ring[(size_t)((start + i) % Tuner::kBuf)];

        float energy = 0.0f;
        for (int i = 0; i < Tuner::kWindow; ++i) energy += win[i] * win[i];
        const float rms = std::sqrt(energy / Tuner::kWindow);
        tuner.livePitch = -1; tuner.confidence = 0;
        if (rms < 0.003f) {
          // Silence: hold the last reading through short dropouts (pluck
          // transients, damped re-plucks) so the display doesn't blank and
          // re-latch; clear only after kMissLimit consecutive misses.
          if (++tuner.missCount >= Tuner::kMissLimit) {
            tuner.lastNote = -1.0f;
            tuner.histLen = 0;
            tuner.histIdx = 0;
            tuner.hasMeasurement = false;
            tuner.pluckSamples = -1;
            tuner.measurementClosed = true;
          }
        } else {
          // NSDF (McLeod): nsdf[tau] = 2*acf[tau] / m[tau], in [-1, 1].
          // Vectorized: one vDSP_conv (window as signal AND filter) yields
          // acf for every lag at once, and m[tau] = E[0,W) + E[tau,tau+W)
          // comes from a prefix sum of squares — the old O(W * tauMax)
          // scalar burst on the audio thread collapses to one fast conv.
          // vDSP_conv needs signal length (kMaxTau+1) + kWindow - 1 = span.
          DSP::conv(win, win, tuner.acf,
                    Tuner::kMaxTau + 1,
                    Tuner::kWindow);
          {
            double c = 0.0;
            tuner.sqPrefix[0] = 0.0;
            for (int i = 0; i < span; ++i) {
              c += (double)win[i] * win[i];
              tuner.sqPrefix[i + 1] = c;
            }
          }
          const double e0 = tuner.sqPrefix[Tuner::kWindow];
          for (int tau = Tuner::kMinTau; tau <= Tuner::kMaxTau; ++tau) {
            const double m = e0 + tuner.sqPrefix[tau + Tuner::kWindow] -
                             tuner.sqPrefix[tau];
            tuner.nsdf[tau] = m > 0.0 ? (float)(2.0 * tuner.acf[tau] / m) : 0.0f;
          }
          // Local maxima after the first positive zero-crossing; take the
          // FIRST peak within 90% of the best (avoids sub-octave picks).
          int peaks[64];
          int nPeaks = 0;
          bool crossed = false;
          for (int tau = Tuner::kMinTau + 1; tau < Tuner::kMaxTau; ++tau) {
            if (!crossed) {
              if (tuner.nsdf[tau - 1] < 0.0f && tuner.nsdf[tau] >= 0.0f) crossed = true;
              continue;
            }
            if (tuner.nsdf[tau] > tuner.nsdf[tau - 1] &&
                tuner.nsdf[tau] >= tuner.nsdf[tau + 1] && tuner.nsdf[tau] > 0.0f) {
              if (nPeaks < 64) peaks[nPeaks++] = tau;
            }
          }
          int chosen = -1;
          if (nPeaks > 0) {
            float best = 0.0f;
            for (int p = 0; p < nPeaks; ++p)
              if (tuner.nsdf[peaks[p]] > best) best = tuner.nsdf[peaks[p]];
            for (int p = 0; p < nPeaks; ++p)
              if (tuner.nsdf[peaks[p]] >= 0.90f * best) { chosen = peaks[p]; break; }
          }
          float midi = -1.0f;
          // The relative peak rule selects a period, not confidence. Reject
          // weak periodicity rather than chasing noise as a string decays.
          if (chosen > 0 && tuner.nsdf[chosen] >= 0.80f) {
            // Parabolic vertex refinement around the NSDF peak.
            const float s0 = tuner.nsdf[chosen - 1];
            const float s1 = tuner.nsdf[chosen];
            const float s2 = tuner.nsdf[chosen + 1];
            float tauF = (float)chosen;
            const float denom = s0 - 2.0f * s1 + s2;
            if (denom < -1e-9f) {
              float delta = (s0 - s2) / (2.0f * denom);
              delta = std::max(-1.0f, std::min(1.0f, delta));
              tauF += delta;
            }
            const float freq = tuner.decimRate / tauF;
            if (freq >= 30.0f && freq <= 1400.0f) {
              midi = 69.0f + 12.0f * std::log2(freq / 440.0f);
              tuner.livePitch = midi;
              tuner.confidence = tuner.nsdf[chosen];
            }
          }
          if (midi < 0.0f) {
            // No confident pitch this frame: same short hold as silence.
            if (++tuner.missCount >= Tuner::kMissLimit) {
              tuner.lastNote = -1.0f;
              tuner.histLen = 0;
              tuner.histIdx = 0;
              tuner.hasMeasurement = false;
            }
          } else {
            tuner.missCount = 0;
            if (!tuner.measurementClosed && tuner.pluckSamples >= sustainStart &&
                tuner.pluckSamples < sustainEnd &&
                tuner.previousRms >= 0.25f * tuner.pluckPeakRms) {
              // Median rejects isolated errors; a 250 ms low-pass calms small
              // movements without averaging across genuinely different notes.
              tuner.noteHist[tuner.histIdx] = midi;
              tuner.histIdx = (tuner.histIdx + 1) % 3;
              tuner.histLen = std::min(tuner.histLen + 1, 3);
              if (tuner.histLen >= 3) {
                const float a = tuner.noteHist[0], b = tuner.noteHist[1], c = tuner.noteHist[2];
                const float median = std::max(std::min(a, b), std::min(std::max(a, b), c));
                const float difference = median - tuner.lastNote;
                const float spread = std::max({a, b, c}) - std::min({a, b, c});
                if (!tuner.hasMeasurement) {
                  // Require three agreeing estimates, then snap to this pluck's
                  // reference rather than blending it with the previous pluck.
                  if (spread <= 0.03f) {
                    tuner.lastNote = median;
                    tuner.hasMeasurement = true;
                  }
                } else if (tuner.lastNote < 0.0f ||
                    (std::fabs(difference) >= 0.5f && spread < 0.1f)) {
                  // Relatch a coherent new string immediately, but smooth
                  // mixed-note windows instead of locking onto their pitch.
                  tuner.lastNote = median;
                } else if (std::fabs(difference) > 0.005f) { // half-cent deadband, not an in-tune snap
                  // Faster catch-up for coarse tuning, steady near the target.
                  const float seconds = std::fabs(difference) > 0.25f ? 0.100f : 0.250f;
                  tuner.lastNote += (1.0f - std::exp(-elapsed / seconds)) * difference;
                }
              }
            }
          }
        }
      }
    }
    if (tuner.lastNote >= 0.0f) {
      const int nearest = std::lround(tuner.lastNote);
      tuner.lastCents = std::max(-50.0f, std::min(50.0f, (tuner.lastNote - nearest) * 100.0f));
    } else {
      tuner.lastCents = 0.0f;
    }
    // Publish results: output ports for host polling, plus patch:Set atom
    // events on the notify port for the UI — only when something actually
    // changed (note change or >=1-cent drift) to keep notify traffic low.
    const int noteI = (int)std::lround(tuner.lastNote);
    const int centsQ = (int)std::lround(tuner.lastCents);
    if (noteI != (int)std::lround(tuner.sentNote) || centsQ != (int)tuner.sentCentsQ) {
      tuner.sentNote = tuner.lastNote;
      tuner.sentCentsQ = (float)centsQ;
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.tunerNote);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, tuner.lastNote);
      lv2_atom_forge_pop(&forge, &frame);
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.tunerCents);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, tuner.lastCents);
      lv2_atom_forge_pop(&forge, &frame);
    }
    tuner.telemetrySamples += sampleCount;
    if (tunerOn && tuner.telemetrySamples >= (uint32_t)(sampleRate * .030)) {
      tuner.telemetrySamples = 0;
      const LV2_URID properties[] = {uris.tunerLive, uris.tunerConfidence, uris.tunerLevel};
      const float values[] = {tuner.livePitch, tuner.confidence,
          tuner.previousRms > 1e-9f ? 20 * std::log10(tuner.previousRms) : -120};
      for (size_t i = 0; i < 3; ++i) {
        LV2_Atom_Forge_Frame frame;
        lv2_atom_forge_frame_time(&forge, 0);
        lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
        lv2_atom_forge_key(&forge, uris.patchProperty); lv2_atom_forge_urid(&forge, properties[i]);
        lv2_atom_forge_key(&forge, uris.patchValue); lv2_atom_forge_float(&forge, values[i]);
        lv2_atom_forge_pop(&forge, &frame);
      }
    }
    *ports.tuner_note = tuner.lastNote;
    *ports.tuner_cents = tuner.lastCents;
  }

  // Before input trim: fast qualified onset, independent tail tracking and
  // mute-aware release. The existing threshold/release controls stay unchanged.
  noiseGate.configure(sampleRate, *ports.gate_threshold, *ports.gate_release);

  const float desiredInput = inputGainCache.get(*ports.input_level, blockRounding);
  float gain = smoothedInputLevel;
  for (uint32_t i = 0; i < sampleCount; ++i) {
    const float in = noiseGate.process(ports.audio_in[i]);
    gain = std::fabs(desiredInput - gain) > kSmoothEpsilon
             ? gain + (desiredInput - gain) * trimSmoothCoeff
             : desiredInput;
    ports.audio_out[i] = in * gain;
  }
  smoothedInputLevel = gain;

  // Pre-amp polyphonic Drop Pitch / Virtual Capo: shifts the gated, trimmed
  // DI before palm-pocket tightening, compression, overdrive, pedal, and amp saturation.
  modelBandLimitOn = portValue(ports.model_band_limit, kModelBandLimitDefault) >= 0.5f;
  modelBandLimitParams = ModelBandLimit::Params{
      ModelBandLimit::clampCutoffHz(portValue(ports.model_band_limit_cutoff, kModelBandLimitCutoffDefault)),
      ModelBandLimit::clampSlope(portValue(ports.model_band_limit_slope, kModelBandLimitSlopeDefault)),
      ModelBandLimit::clampRippleDb(portValue(ports.model_band_limit_ripple, kModelBandLimitRippleDefault)),
  };
  const int dropSemitones = clampDropPitch(portValue(ports.drop_pitch, kDropPitchDefault));
  const DropPitch::Params dropPitchParams{
      portValue(ports.drop_pitch_attack, kDropPitchAttackDefault),
      portValue(ports.drop_pitch_sustain, kDropPitchSustainDefault),
  };
  dropPitch.process(ports.audio_out, sampleCount, dropSemitones, dropPitchParams);

  // Palm-mute decay & dead-string stop-thump pocket tightener (active when
  // Analog Stages upgrade + Input Gate + Amp model are active; bit-exact 0 dB
  // on 0..28 ms chug attacks and sustained chords). Placed after Drop Pitch
  // (exact bit-transparent bypass at 0 st) so <155 Hz tightening acts on actual
  // post-shift frequencies and stretched decay tails.
  const bool pocketActive =
      (upgradesApplied & EngineMode::kUpgradeAnalogStages) != 0u &&
      *ports.gate_threshold > -79.99f &&
      (*ports.amp_enabled >= 0.5f) &&
      models[stageIndex(Stage::Amp)] != nullptr;
  palmPocket.process(ports.audio_out, sampleCount, sampleRate, pocketActive);

  // Feed-forward guitar compressor before the pedal/amp chain.
  // Amount progressively lowers threshold (-12 -> -36 dB), raises ratio
  // (1:1 -> 6:1), and adds up to 6 dB makeup. Attack (1..100 ms, default 8 ms)
  // and release (10..1000 ms, default 120 ms) smooth gain reduction with a 6 dB
  // soft knee to retain pick definition without pumping.
  // Port 184 (compressor_enabled) bypasses the compressor when toggled off.
  const bool compEnabled = !ports.compressor_enabled || *ports.compressor_enabled >= 0.5f;
  const float compEnhanced = (upgradesApplied & EngineMode::kUpgradeCompressors) != 0u;
  const float attackMs = std::max(0.1f, portValue(ports.compressor_attack, kCompressorAttackDefault));
  const float releaseMs = std::max(1.0f, portValue(ports.compressor_release, kCompressorReleaseDefault));
  preCompressor.process(ports.audio_out, sampleCount, *ports.compressor,
                        attackMs, releaseMs, compEnabled, compEnhanced != 0.0f);

  // Auto-cab bypass DISABLED (user decision, 2026-08-29): the user manages
  // cab on/off themselves with the ON button, so the cab now always follows
  // cab_enabled — full-rig amp captures no longer silently disconnect the
  // cab stage. The auto_cab port and the cab_auto_bypassed output keep their
  // meanings (cab_auto_bypassed now stays 0) for session/UI compatibility.
  const bool desiredEnabled[kStageCount] = {
      *ports.pedal_enabled >= 0.5f,
      *ports.amp_enabled >= 0.5f,
      *ports.cab_enabled >= 0.5f,
      portValue(ports.cab2_enabled, 0.0f) >= 0.5f,
      portValue(ports.pedal2_enabled, 0.0f) >= 0.5f,
      portValue(ports.pedal3_enabled, 0.0f) >= 0.5f};
  const float orderValue = portValue(ports.pedal_order, 0.0f);
  desiredPedalOrder = std::isfinite(orderValue) ?
      static_cast<int>(std::clamp(orderValue, 0.0f, 5.0f) + 0.5f) : 0;
  if (desiredPedalOrder != appliedPedalOrder) startTransitionFadeOut();
  if (ports.cab_auto_bypassed)
    *ports.cab_auto_bypassed = 0.0f;

  // An enable toggle switches a (possibly high-gain) stage in or out mid
  // waveform — a click. Latch the toggles through the same equal-power fade
  // as a model swap: fade out, apply at the zero crossing, fade back in.
  if (!enabledLatched) {
    for (size_t st = 0; st < kStageCount; ++st)
      appliedEnabled[st] = desiredEnabled[st];
    enabledLatched = true;
  } else {
    for (size_t st = 0; st < kStageCount; ++st) {
      if (desiredEnabled[st] != appliedEnabled[st]) {
        startTransitionFadeOut();
        break;
      }
    }
  }
  const auto& enabled = appliedEnabled;

  for (size_t i = 0; i < kRackCount; ++i) {
    const float value = portValue(ports.rack_enabled[i], 1.0f);
    requestedRacks[i] = !std::isfinite(value) || value >= 0.5f;
  }
  if (!racksLatched) {
    appliedRacks = requestedRacks;
    racksLatched = true;
  }
  const auto rackOn = [&](Rack rack) { return appliedRacks[static_cast<size_t>(rack)]; };

  const float tubeSelection = portValue(ports.power_tube_type, 0.0f);
  const int desiredTube = std::isfinite(tubeSelection)
      ? PowerTube::clampProfile(static_cast<int>(std::clamp(tubeSelection, 0.0f,
            static_cast<float>(PowerTube::kProfileCount - 1)) + 0.5f))
      : PowerTube::kCaptured;
  const float tubeCharacter = PowerTube::clampCharacter(
      portValue(ports.power_tube_character, kPowerTubeCharacterDefault));
  if (!tubeLatched) {
    tubeRequested = tubeApplied = desiredTube;
    tubeLatched = true;
  } else if (desiredTube != tubeRequested) {
    tubeRequested = desiredTube;
    const bool audibleTube = rackOn(Rack::PowerTube) &&
        models[stageIndex(Stage::Amp)] && appliedEnabled[stageIndex(Stage::Amp)] &&
        (ampAdvanced.hasTubeCharacter() || (tubeCharacter > 0.0f &&
            (tubeApplied != PowerTube::kCaptured || tubeRequested != PowerTube::kCaptured)));
    if (audibleTube) {
      startTransitionFadeOut();
    } else {
      // Offline/neutral edits must not disturb the shared legacy Power envelope.
      tubeApplied = tubeRequested;
    }
  }
  // Both OFF skips post-amp processing, so clear only the inactive tube's
  // character here. The shared Power filters, smoothers and envelope stay intact.
  if (!rackOn(Rack::PowerTube) || tubeApplied == PowerTube::kCaptured)
    ampAdvanced.resetTubeCharacter();

  // Output-transformer profiles are part of the amp block.  Changes use the
  // same click-safe zero crossing as model and bypass changes; the existing
  // capture remains bit-identical by default (profile 0).
  const float transformerSelection = portValue(ports.transformer_type, 0.0f);
  const int desiredTransformer = std::isfinite(transformerSelection)
      ? static_cast<int>(std::clamp(transformerSelection, 0.0f,
            static_cast<float>(OutputTransformer::kBassIron)) + 0.5f)
      : OutputTransformer::kCaptured;
  TransformerAdjustments transformerAdjustments;
  for (size_t i = 0; i < transformerAdjustments.size(); ++i) {
    const auto& c = kTransformerControls[i];
    const float value = portValue(ports.transformer_adjustments[i], c.defaultValue);
    transformerAdjustments[i] = std::isfinite(value)
        ? std::clamp(value, c.minimum, c.maximum) : c.defaultValue;
  }
  if (!transformerLatched) {
    transformerRequested = transformerApplied = desiredTransformer;
    transformerLatched = true;
  } else if (desiredTransformer != transformerRequested) {
    transformerRequested = desiredTransformer;
    if (models[stageIndex(Stage::Amp)] && appliedEnabled[stageIndex(Stage::Amp)] &&
        rackOn(Rack::Transformer)) {
      startTransitionFadeOut();
    } else {
      // With no active amp there is no transformer signal/state to protect,
      // so avoid needlessly dipping an otherwise dry/bypassed chain.
      transformerApplied = transformerRequested;
      outputTransformer.reset();
    }
  }

  // Generic speaker-load interaction is opt-in. Auto resolves from each
  // active cabinet's committed path without changing the host-visible profile.
  int desiredSpeaker = SpeakerDynamics::kCaptured;
  int desiredSpeakerB = SpeakerDynamics::kCaptured;
  resolveSpeakerProfiles(desiredSpeaker, desiredSpeakerB);
  if (!speakerLatched) {
    speakerRequested = speakerApplied = desiredSpeaker;
    speakerBRequested = speakerBApplied = desiredSpeakerB;
    speakerLatched = true;
  } else if (desiredSpeaker != speakerRequested || desiredSpeakerB != speakerBRequested) {
    speakerRequested = desiredSpeaker;
    speakerBRequested = desiredSpeakerB;
    const bool audibleSpeaker = rackOn(Rack::Speaker) &&
        models[stageIndex(Stage::Amp)] && appliedEnabled[stageIndex(Stage::Amp)];
    if (audibleSpeaker) {
      startTransitionFadeOut();
    } else if (transitionPhase != TransitionPhase::FadeOut) {
      speakerApplied = speakerRequested;
      speakerBApplied = speakerBRequested;
      speakerDynamics.reset();
      speakerDynamicsB.reset();
      speakerPins.reset();
      speakerPinsB.reset();
    }
  }

  // Do not change wet-tail routing halfway through an existing model fade.
  if (requestedRacks != appliedRacks && transitionPhase == TransitionPhase::Steady) {
    rackTransitionActive = true;
    startTransitionFadeOut();
  }

  const bool desiredCenterBlend =
      portValue(ports.spatial_center_blend, kSpatialCenterBlendDefault) >= 0.5f;
  if (!centerBlendLatched) {
    centerBlendRequested = centerBlendApplied = desiredCenterBlend;
    centerBlendLatched = true;
  } else if (desiredCenterBlend != centerBlendRequested) {
    centerBlendRequested = desiredCenterBlend;
    if (rackOn(Rack::Spatial) && appliedEnabled[2] && appliedEnabled[3] &&
        (models[2] || irs[2]) && (models[3] || irs[3])) {
      startTransitionFadeOut();
    } else if (transitionPhase != TransitionPhase::FadeOut) {
      centerBlendApplied = centerBlendRequested;
      centerStereoizer.reset();
    }
  }

  // ---- Oversample mode change detection (per stage) ----
  // Models carry their rate domain baked in at load time (dilation factor
  // and/or created at Nx * sessionRate), so any mode change re-sends the
  // loaded paths through the worker. Until a matching swap lands, osApplied
  // keeps the stage and its old model in their existing processing domain.
  // The cab (index 2) rides the amp's domain, so only pedal/amp are watched.
  bool oversampleChanged = false;
  for (size_t st = 0; st < 2; ++st) {
    const int mode = stageOversample(st);
    if (mode != osRequested[st]) {
      osRequested[st] = mode;
      oversampleChanged = true;
    }
  }
  if (oversampleChanged)
    reloadModelsForOversample();

  const bool autoTrim = desiredAutoTrim();
  if (autoTrim != cabIrAutoTrimRequested) {
    cabIrAutoTrimRequested = autoTrim;
    reloadWavIrsForTrim();
  }

  // ---- Interface input dBu calibration & DSP sound-upgrade A/B latching ----
  const float reqCalibrationDbu = EngineMode::requestedInputCalibrationDbu();
  if (!calibrationLatched) {
    EngineMode::commitRequested();
    calibrationDbuRequested = calibrationDbuApplied = EngineMode::inputCalibrationDbu();
    calibrationLatched = true;
  } else if (std::fabs(reqCalibrationDbu - calibrationDbuRequested) > 1.0e-4f) {
    calibrationDbuRequested = reqCalibrationDbu;
    if (std::fabs(reqCalibrationDbu - EngineMode::inputCalibrationDbu()) > 1.0e-4f) {
      // Runtime UI change via EngineMode::requestInputCalibrationDbu(): fade to silence before committing.
      startTransitionFadeOut();
    } else {
      // Immediate setInputCalibrationDbu() (e.g. unit test harness): update tracked state directly.
      calibrationDbuApplied = reqCalibrationDbu;
    }
  }

  const uint32_t reqUpgrades = EngineMode::requestedUpgradesMask();
  if (!upgradesLatched) {
    EngineMode::commitRequested();
    upgradesRequested = upgradesApplied = EngineMode::upgradesMask();
    upgradesLatched = true;
  } else if (reqUpgrades != upgradesRequested) {
    upgradesRequested = reqUpgrades;
    if (reqUpgrades != EngineMode::upgradesMask()) {
      const uint32_t pendingDiff = reqUpgrades ^ upgradesApplied;
      if ((pendingDiff & (EngineMode::kUpgradeSpaceReverbAndRoom |
                          EngineMode::kUpgradeCompressors)) != 0u) {
        rackTransitionActive = true;
      }
      startTransitionFadeOut();
    } else {
      const uint32_t diff = upgradesApplied ^ reqUpgrades;
      upgradesApplied = reqUpgrades;
      bool dummyShelfSnap = false;
      applyUpgradeTransitions(diff, dummyShelfSnap);
    }
  }

  // Converter histories belong to a particular grouping of active stages.
  // If bypass, model presence, cab type, or an applied factor changes, a
  // group may acquire a different owner bank; reset all histories instead of
  // reusing stale samples from the last time that bank happened to run.
  uint64_t topology = 0;
  for (size_t st = 0; st < kStageCount; ++st) {
    const uint64_t state = (enabled[st] ? 1u : 0u)
                         | (models[st] ? 2u : 0u)
                         | (irs[st] ? 4u : 0u)
                         | ((uint64_t)(truePipelineFactor(osApplied[st], sampleRate) + 1) << 3)
                         | ((uint64_t)nativeDecimation(st) << 10)
                         | ((activeRateBundles[st] ? 1ULL : 0ULL) << 14);
    topology = (topology * 1099511628211ULL) ^ state;
  }
  topology = (topology * 1099511628211ULL) ^ static_cast<uint64_t>(appliedPedalOrder);
  const bool splitDualActiveTopology = appliedRacks[static_cast<size_t>(Rack::Speaker)] &&
      enabled[2] && (models[2] || irs[2]) &&
      enabled[3] && (models[3] || irs[3]) &&
      (speakerApplied != speakerBApplied);
  topology = (topology * 1099511628211ULL) ^ (splitDualActiveTopology ? 1ULL : 0ULL);
  if (topology != osTopologySignature) {
    osTopologySignature = topology;
    for (auto& stageUp : osUp)
      for (auto& up : stageUp) up.reset();
    for (auto& stageDown : osDown)
      for (auto& down : stageDown) down.reset();
    for (auto& bank : analogUp)
      for (auto& up : bank) up.reset();
    for (auto& bank : analogDown)
      for (auto& down : bank) down.reset();
    for (auto& down : splitSpeakerDown) down.reset();
    for (size_t st = 0; st < kStageCount; ++st) {
      resetNativeStream(st);
      resetRationalStageStream(st);
    }
  }

  // ---- Stage processing with per-stage oversample domains ----
  // TRUE-Nx stages run inside a genuine UP -> model@Nx -> DOWN cascade
  // (chain of 2x half-band pairs). NONE and LEGACY stages run at base rate.
  // The nonlinear stages are the aliasing sources, so only they get TRUE
  // domains; the cab WAV IR and EQ stay at base rate. A .nam cab follows the
  // AMP's TRUE factor. With a second cabinet engaged, Cab A uses an independent
  // True domain from the shared post-amp tap and Cab B is delayed to match it.
  const bool cabAActive = enabled[2] && (models[2] || irs[2]);
  const bool parallelCabs = enabled[3] && (models[3] || irs[3]);
  const bool splitDualSpeaker = cabAActive && parallelCabs && (speakerApplied != speakerBApplied);
  const PinBands sculptPinBands = pinBands(PinEqPane::Sculpt);
  const PinBands transformerPinBands = pinBands(PinEqPane::Transformer);
  const PinBands speakerPinBands = pinBands(PinEqPane::Speaker);
  float blockPreAmpPeak = 0.0f;
  float blockPostAmpPeak = 0.0f;
  bool ampMetersCapturedThisSlice = false;
  uint32_t cabBPreparedFrames = 0;
  bool sliceCanCacheCabB = false;
  bool splitCabBPreparedThisSlice = false;
  size_t splitCabBDomainCount = 0;
  // One stage. The amp stage has analog-modelled stages in front of its model
  // (overdrive, Amp Drive, Pre-Amp Tonal Sculpt) and behind it (power stage,
  // output transformer, speaker dynamics). `parts` selects them, so a
  // native-rate amp model can run each part in its own domain.
  enum : unsigned { kPartPre = 1u, kPartModel = 2u, kPartPost = 4u, kPartAll = 7u };
  auto applyModel = [&](size_t stage, NeuralAudio::NeuralModel* model,
                        float* samples, size_t count, double domainRate,
                        unsigned parts = kPartAll,
                        bool* domainNonlinear = nullptr,
                        float* busDbu = nullptr,
                        bool hasDownstreamAmp = false) {
    if (stage == 1 && (parts & kPartPre)) {
      // The overdrive is a pedal in front of the amp, so it precedes Amp Drive.
      const bool analogEnhanced = (upgradesApplied & EngineMode::kUpgradeAnalogStages) != 0u;
      const bool odOn = portValue(ports.od_enabled, 0.0f) >= 0.5f;
      overdrive.process(samples, count, domainRate, portValue(ports.od_drive, 0.0f),
                        portValue(ports.od_tone, Overdrive::kToneDefault),
                        portValue(ports.od_level, 0.0f),
                        portValue(ports.od_tight, Overdrive::kTightDefault),
                        portValue(ports.od_voicing, 0.0f), odOn, analogEnhanced);
      const bool odNonlinear = odOn && !overdrive.isPureClean();
      if (odNonlinear && domainNonlinear) *domainNonlinear = true;
      const float target = ampGainCache.get(*ports.amp_drive, blockRounding);
      const float coeff = ampDriveRateCache.get(domainRate, blockRounding);
      for (size_t i = 0; i < count; ++i) {
        smoothedAmpDrive += (target - smoothedAmpDrive) * coeff;
        samples[i] *= smoothedAmpDrive;
      }
      if (rackOn(Rack::Sculpt)) {
        ampAdvanced.processPreAmp(samples, count, domainRate,
                                  *ports.bright, *ports.input_eq,
                                  portValue(ports.mid_push, 0.0f),
                                  *ports.amp_drive, analogEnhanced);
        float* channels[1] = {samples};
        sculptPins.process(channels, 1, count, domainRate, sculptPinBands);
      }
      for (size_t i = 0; i < count; ++i) {
        const float a = std::fabs(samples[i]);
        if (a > blockPreAmpPeak) blockPreAmpPeak = a;
      }
    }
    if (parts & kPartModel) {
      runModel(stage, model, samples, count, domainRate,
               domainNonlinear ? *domainNonlinear : false,
               busDbu, hasDownstreamAmp);
      if (domainNonlinear) *domainNonlinear = true;
    }
    if (stage == stageIndex(Stage::Amp) && (parts & kPartPost)) {
      const bool analogEnhanced = (upgradesApplied & EngineMode::kUpgradeAnalogStages) != 0u;
      const bool powerOn = rackOn(Rack::Power);
      const int tubeProfile = rackOn(Rack::PowerTube) ? tubeApplied : PowerTube::kCaptured;
      const bool activeTube = tubeProfile != PowerTube::kCaptured &&
          (tubeCharacter > 0.0f || ampAdvanced.hasTubeCharacter());
      if (powerOn || activeTube)
        ampAdvanced.processPostAmp(samples, count, domainRate,
                                  powerOn ? *ports.presence : 0.0f,
                                  powerOn ? *ports.depth : 0.0f,
                                  powerOn ? *ports.sag : 0.0f,
                                  powerOn ? *ports.bias : 0.0f,
                                  powerOn ? *ports.negative_feedback : 0.0f,
                                  powerOn ? *ports.master : 0.0f,
                                  tubeProfile, tubeCharacter, analogEnhanced);
      if (rackOn(Rack::Transformer)) {
        outputTransformer.process(samples, count, domainRate, transformerApplied,
                                transformerAdjustments);
        float* channels[1] = {samples};
        transformerPins.process(channels, 1, count, domainRate, transformerPinBands);
      }
      if (rackOn(Rack::Speaker)) {
        const float dampingArg = powerOn ? *ports.negative_feedback * 0.01f : 0.0f;
        const float dynDampScale = (powerOn || activeTube)
            ? static_cast<float>(ampAdvanced.lastDynamicDamping()) : 1.0f;
        const bool splitHere = splitDualSpeaker && sliceCanCacheCabB &&
                               activeRateBundles[stageIndex(Stage::Amp)] == nullptr &&
                               domainRate >= sampleRate - 0.5 &&
                               count <= splitSpeakerScratch.size();
        const bool deferDualSpeakerToPost = splitDualSpeaker && !splitHere;
        if (splitHere) {
          std::memcpy(splitSpeakerScratch.data(), samples, count * sizeof(float));
          speakerDynamicsB.setDynamicDampingScale(dynDampScale);
          speakerDynamicsB.process(splitSpeakerScratch.data(), count, domainRate,
                                   speakerBApplied,
                                   *ports.speaker_drive, *ports.speaker_compression,
                                   *ports.speaker_thump, *ports.speaker_resonance,
                                   dampingArg);
          float* channelsB[1] = {splitSpeakerScratch.data()};
          speakerPinsB.process(channelsB, 1, count, domainRate, speakerPinBands);
          splitCabBDomainCount = count;
          splitCabBPreparedThisSlice = true;
        }
        if (!deferDualSpeakerToPost) {
          const int singleProfile = (!cabAActive && parallelCabs)
              ? speakerBApplied : speakerApplied;
          speakerDynamics.setDynamicDampingScale(dynDampScale);
          speakerDynamics.process(samples, count, domainRate, singleProfile,
                                  *ports.speaker_drive, *ports.speaker_compression,
                                  *ports.speaker_thump, *ports.speaker_resonance,
                                  dampingArg);
          float* channels[1] = {samples};
          speakerPins.process(channels, 1, count, domainRate, speakerPinBands);
        }
      }
      // Capture in the amp's domain, before a grouped NAM cabinet or decimation.
      for (size_t i = 0; i < count; ++i)
        blockPostAmpPeak = std::max(blockPostAmpPeak, std::fabs(samples[i]));
      ampMetersCapturedThisSlice = true;
    }
  };

  // UP(f) -> body(domain, count, rate) -> DOWN(f) on one of the amp's analog
  // converter banks. A native-rate amp model cannot join a True domain, so
  // its analog stages get their own.
  auto runAnalogDomain = [&](size_t bank, float* samples, uint32_t count, int f,
                             auto&& body) -> uint32_t {
    const size_t levels = cascadeLevels(f);
    float* bufs[2] = {analogScratch[bank][0].data(), analogScratch[bank][1].data()};
    size_t n = analogUp[bank][0].process(samples, count, bufs[0]);
    for (size_t c = 1; c < levels && n > 0; ++c)
      n = analogUp[bank][c].process(bufs[(c - 1) % 2], n, bufs[c % 2]);
    float* domain = bufs[(levels - 1) % 2];
    if (n + 64 > analogScratch[bank][0].size()) return count;
    if (n == 0) return 0;
    body(domain, n, sampleRate * f);
    size_t back = n;
    const float* dnIn = domain;
    for (size_t c = levels; c-- > 0;) {
      float* dnOut = (c == 0) ? samples : bufs[(c - 1) % 2];
      back = analogDown[bank][c].process(dnIn, back, dnOut);
      dnIn = dnOut;
    }
    if (back < count) {
      const float fill = back > 0 ? samples[back - 1] : samples[0];
      for (size_t i = back; i < count; ++i) samples[i] = fill;
    }
    return static_cast<uint32_t>(back);
  };

  // Process one or more consecutive models inside ONE TRUE domain. `owner`
  // supplies this group's streaming converter state; stages[] remains in
  // signal-chain order.
  auto processTrueGroup = [&](size_t owner, const size_t* stages,
                              size_t stageCount, float* samples,
                              uint32_t count, int f,
                              bool initialNonlinear,
                              float* busDbu = nullptr,
                              bool hasDownstreamAmp = false,
                              double baseRateOverride = 0.0) -> uint32_t {
    const double baseRate = baseRateOverride > 0.0 ? baseRateOverride : sampleRate;
    const size_t levels = cascadeLevels(f);
    float* bufs[2] = {osScratch[owner].data(), osScratch2[owner].data()};
    size_t n = osUp[owner][0].process(samples, count, bufs[0]);
    for (size_t c = 1; c < levels && n > 0; ++c)
      n = osUp[owner][c].process(bufs[(c - 1) % 2], n, bufs[c % 2]);
    float* domain = bufs[(levels - 1) % 2];
    if (n == 0 || n + 64 > osScratch[owner].size())
      return count;
    bool groupNonlinear = initialNonlinear;
    for (size_t i = 0; i < stageCount; ++i)
      applyModel(stages[i], models[stages[i]], domain, n, baseRate * f,
                 kPartAll, &groupNonlinear, busDbu, hasDownstreamAmp);

    size_t back = n;
    const float* dnIn = domain;
    for (size_t c = levels; c-- > 0;) {
      float* dnOut = (c == 0) ? samples : bufs[(c - 1) % 2];
      back = osDown[owner][c].process(dnIn, back, dnOut);
      dnIn = dnOut;
    }
    if (back < count) {
      const float fill = back > 0 ? samples[back - 1] : samples[0];
      for (size_t i = back; i < count; ++i) samples[i] = fill;
    }
    return static_cast<uint32_t>(back);
  };

  // ---- Chain NAM stages, merging adjacent compatible TRUE domains ----
  // The chain runs in maxBufferSize slices so a host that exceeds the
  // negotiated maxBlockLength cannot overrun NeuralAudio's fixed buffers.
  float* chain = osChain.data();
  bool cabProcessed = false;
  bool modelProcessed = false;
  uint32_t latencyFrames = 0;
  const uint32_t sliceMax = static_cast<uint32_t>(std::max(1, maxBufferSize));
  // Keep the original serial sequence verbatim when extra slots are inactive.
  static constexpr size_t orders[6][3] = {{0,4,5},{0,5,4},{4,0,5},{4,5,0},{5,0,4},{5,4,0}};
  const bool extraPedalsActive = (enabled[4] && models[4]) || (enabled[5] && models[5]);
  size_t serial[kSerialStageCount + 2];
  size_t serialCount = 0;
  for (size_t slot : orders[appliedPedalOrder])
    if ((slot == 0 && !extraPedalsActive) || (enabled[slot] && models[slot])) serial[serialCount++] = slot;
  serial[serialCount++] = 1;
  serial[serialCount++] = 2;
  const bool hasActiveAmpModel = enabled[stageIndex(Stage::Amp)] &&
                                 models[stageIndex(Stage::Amp)] != nullptr;
  for (uint32_t off = 0; off < sampleCount; off += sliceMax) {
    const uint32_t sliceLen = std::min(sliceMax, sampleCount - off);
    float* io = ports.audio_out + off;
    std::memcpy(chain, io, sliceLen * sizeof(float));
    uint32_t n = sliceLen;
    bool baseDomainNonlinear = false;
    float sliceBusDbu = calibrationDbuApplied;
    ampMetersCapturedThisSlice = false;
    sliceCanCacheCabB = splitDualSpeaker && (off + sliceLen <= cabBChain.size());
    splitCabBPreparedThisSlice = false;
    splitCabBDomainCount = 0;
    auto finishSplitCabBSlice = [&](uint32_t outCount, int factor) noexcept {
      if (!splitCabBPreparedThisSlice) return;
      splitCabBPreparedThisSlice = false;
      float* dst = cabBChain.data() + off;
      if (factor <= 1) {
        const uint32_t copyN = std::min<uint32_t>(outCount, static_cast<uint32_t>(splitCabBDomainCount));
        if (copyN > 0) std::memcpy(dst, splitSpeakerScratch.data(), copyN * sizeof(float));
        if (copyN < outCount) {
          const float fill = copyN > 0 ? dst[copyN - 1] : 0.0f;
          std::fill(dst + copyN, dst + outCount, fill);
        }
      } else {
        const size_t levels = cascadeLevels(factor);
        float* bufs[2] = {splitSpeakerScratch.data(), splitSpeakerScratch2.data()};
        size_t back = splitCabBDomainCount;
        const float* dnIn = bufs[0];
        for (size_t c = levels; c-- > 0;) {
          float* dnOut = (c == 0) ? dst : ((dnIn == bufs[0]) ? bufs[1] : bufs[0]);
          back = splitSpeakerDown[c].process(dnIn, back, dnOut);
          dnIn = dnOut;
        }
        if (back < outCount) {
          const float fill = back > 0 ? dst[back - 1] : 0.0f;
          for (size_t i = back; i < outCount; ++i) dst[i] = fill;
        }
      }
      cabBPreparedFrames = off + outCount;
    };
    for (size_t position = 0; position < serialCount;) {
      const size_t st = serial[position];
      if (st == 2 && !ampMetersCapturedThisSlice) {
        // With no active amp, both boundaries carry the post-pedal signal.
        for (uint32_t i = 0; i < sliceLen; ++i) {
          const float a = std::fabs(chain[i]);
          if (a > blockPreAmpPeak) blockPreAmpPeak = a;
          if (a > blockPostAmpPeak) blockPostAmpPeak = a;
        }
        ampMetersCapturedThisSlice = true;
      }

      const bool deferredCab = st == 2 && (irs[2] != nullptr || parallelCabs);
      if (!enabled[st] || !models[st] || deferredCab) {
        ++position;
        continue;
      }

      // Tier 1.1: Non-divisible model rate (e.g. 44.1 kHz WaveNet/LSTM in a
      // 48/96/192 kHz session) runs inside its own 147/160 rational domain.
      if (activeRateBundles[st] != nullptr) {
        const auto* rateBundle = activeRateBundles[st];
        const int decimation = nativeDecimation(st);
        const int f = decimation == 0 ? truePipelineFactor(osApplied[st], sampleRate) : 1;
        const bool initialNonlinear = (sampleRate > 48500.0) && baseDomainNonlinear;
        n = runRationalStageDomain(st, chain, n, [&](float* midBuf, uint32_t m, double midRate) {
          if (decimation > 1) {
            runNativeDomain(st, midBuf, m, decimation,
                            [&](float* domain, uint32_t dm, double rate) {
                              applyModel(st, models[st], domain, dm, rate, kPartAll,
                                         &baseDomainNonlinear, &sliceBusDbu, hasActiveAmpModel);
                            }, midRate);
          } else if (f > 1) {
            processTrueGroup(st, &st, 1, midBuf, m, f, initialNonlinear,
                             &sliceBusDbu, hasActiveAmpModel, midRate);
          } else {
            applyModel(st, models[st], midBuf, m, midRate, kPartAll,
                       &baseDomainNonlinear, &sliceBusDbu, hasActiveAmpModel);
          }
        });
        baseDomainNonlinear = true;
        if (off == 0) {
          uint32_t stageLat = rateBundle->rateLatencyFrames;
          if (decimation > 1) {
            stageLat += static_cast<uint32_t>(std::lround(
                nativeLatencyFrames(decimation) * sampleRate / rateBundle->resampledBaseRate));
          } else if (decimation == 0 && f > 1) {
            stageLat += static_cast<uint32_t>(std::lround(
                cascadeLatencyFrames(f) * sampleRate / rateBundle->resampledBaseRate));
          }
          latencyFrames += stageLat;
        }
        modelProcessed = true;
        if (st == 2) cabProcessed = true;
        ++position;
        continue;
      }

      // Non-adaptable models (LSTM, ...) run at their own rate: decimate the
      // session stream, process, interpolate back. Same rate = plain base path.
      const int decimation = nativeDecimation(st);
      const int analogFactor = decimation > 0 && st == stageIndex(Stage::Amp)
          ? truePipelineFactor(osApplied[st], sampleRate) : 0;
      if (analogFactor > 1) {
        const uint32_t requested = n;
        n = runAnalogDomain(0, chain, n, analogFactor,
                            [&](float* domain, size_t m, double rate) {
                              applyModel(st, models[st], domain, m, rate, kPartPre,
                                         nullptr, &sliceBusDbu, hasActiveAmpModel);
                            });
        if (decimation > 1) {
          n = runNativeDomain(st, chain, n, decimation,
                              [&](float* domain, uint32_t m, double rate) {
                                applyModel(st, models[st], domain, m, rate, kPartModel,
                                           nullptr, &sliceBusDbu, hasActiveAmpModel);
                              });
        } else {
          applyModel(st, models[st], chain, n, sampleRate, kPartModel,
                     nullptr, &sliceBusDbu, hasActiveAmpModel);
        }
        const uint32_t nBeforeAnalog = n;
        n = runAnalogDomain(1, chain, n, analogFactor,
                            [&](float* domain, size_t m, double rate) {
                              applyModel(st, models[st], domain, m, rate, kPartPost,
                                         nullptr, &sliceBusDbu, hasActiveAmpModel);
                            });
        if (splitCabBPreparedThisSlice) {
          finishSplitCabBSlice(nBeforeAnalog, analogFactor);
          if (n < requested) {
            std::fill(cabBChain.data() + off + n, cabBChain.data() + off + requested, 0.0f);
            cabBPreparedFrames = off + requested;
          }
        }
        if (n < requested) std::fill(chain + n, chain + requested, 0.0f);
        if (off == 0)
          latencyFrames += 2 * cascadeLatencyFrames(analogFactor) +
                           nativeLatencyFrames(decimation);
        modelProcessed = true;
        ++position;
        continue;
      }
      if (decimation > 0) {
        if (decimation > 1) {
          n = runNativeDomain(st, chain, n, decimation,
                              [&](float* domain, uint32_t m, double rate) {
                                applyModel(st, models[st], domain, m, rate, kPartAll,
                                           nullptr, &sliceBusDbu, hasActiveAmpModel);
                              });
          if (off == 0) latencyFrames += nativeLatencyFrames(decimation);
        } else {
          applyModel(st, models[st], chain, n, sampleRate, kPartAll,
                     nullptr, &sliceBusDbu, hasActiveAmpModel);
          finishSplitCabBSlice(n, 1);
        }
        modelProcessed = true;
        if (st == 2) cabProcessed = true;
        ++position;
        continue;
      }

      const int f = truePipelineFactor(osApplied[st], sampleRate);
      if (f <= 1) {
        applyModel(st, models[st], chain, n, sampleRate, kPartAll,
                   &baseDomainNonlinear, &sliceBusDbu, hasActiveAmpModel);
        finishSplitCabBSlice(n, 1);
        modelProcessed = true;
        if (st == 2) cabProcessed = true;
        ++position;
        continue;
      }

      size_t group[kSerialStageCount + 2] = {st};
      size_t groupCount = 1;
      size_t next = position + 1;
      while (next < serialCount && enabled[serial[next]] && models[serial[next]] &&
             !(serial[next] == 2 && (irs[2] || parallelCabs)) &&
             activeRateBundles[serial[next]] == nullptr &&
             nativeDecimation(serial[next]) == 0 &&
             truePipelineFactor(osApplied[serial[next]], sampleRate) == f) {
        group[groupCount++] = serial[next++];
      }
      const uint32_t nBeforeGroup = n;
      // At <= 48 kHz session rates, osUp already band-limits the input below
      // 24 kHz; at > 48 kHz (e.g. 96 kHz), upstream nonlinearities on the base
      // bus can carry 24..48 kHz content into the new True group.
      const bool groupInitialNonlinear =
          (sampleRate > 48500.0) && baseDomainNonlinear;
      n = processTrueGroup(st, group, groupCount, chain, n, f,
                           groupInitialNonlinear, &sliceBusDbu, hasActiveAmpModel);
      baseDomainNonlinear = true;
      finishSplitCabBSlice(nBeforeGroup, f);
      modelProcessed = true;
      if (off == 0) latencyFrames += cascadeLatencyFrames(f);
      if (group[groupCount - 1] == 2) cabProcessed = true;
      position = next;
    }
    if (!ampMetersCapturedThisSlice) {
      for (uint32_t i = 0; i < sliceLen; ++i) {
        const float a = std::fabs(chain[i]);
        if (a > blockPreAmpPeak) blockPreAmpPeak = a;
        if (a > blockPostAmpPeak) blockPostAmpPeak = a;
      }
    }
    std::memcpy(io, chain, sliceLen * sizeof(float));
  }
  // Parallel cabinets run independently (True oversampling or native-rate
  // resampling); report the longer branch and delay the other to match it in
  // processPostChain.
  if (parallelCabs) {
    uint32_t extraA = 0, extraB = 0;
    parallelCabExtras(extraA, extraB);
    latencyFrames += std::max(extraA, extraB);
  }
  latencyFrames += static_cast<uint32_t>(dropPitch.latencySamples(dropSemitones));
  if (ports.latency)
    *ports.latency = static_cast<float>(latencyFrames);

  processPostChain(ports.audio_out, sampleCount, cabProcessed, modelProcessed,
                   desiredEnabled, cabBPreparedFrames);

  // ---- Pre-amp level meter (after pedal + pre-amp sculpt, before amp model) ----
  {
    const float blockDb = blockPreAmpPeak > 1e-9f ? 20.0f * std::log10(blockPreAmpPeak) : -120.0f;
    const float releasePerBlock = 20.0f * (float)sampleCount / (float)sampleRate;
    if (blockDb >= preAmpMeter.lastDb)
      preAmpMeter.lastDb = blockDb;
    else
      preAmpMeter.lastDb = std::max(blockDb, preAmpMeter.lastDb - releasePerBlock);
    if (std::fabs(preAmpMeter.lastDb - preAmpMeter.sentDb) >= 0.5f) {
      preAmpMeter.sentDb = preAmpMeter.lastDb;
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.preAmpDb);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, preAmpMeter.lastDb);
      lv2_atom_forge_pop(&forge, &frame);
    }
  }

  // ---- Post-amp level meter (after amp + post-amp effects, before cabinet) ----
  {
    const float blockDb = blockPostAmpPeak > 1e-9f ? 20.0f * std::log10(blockPostAmpPeak) : -120.0f;
    const float releasePerBlock = 20.0f * (float)sampleCount / (float)sampleRate;
    if (blockDb >= postAmpMeter.lastDb)
      postAmpMeter.lastDb = blockDb;
    else
      postAmpMeter.lastDb = std::max(blockDb, postAmpMeter.lastDb - releasePerBlock);
    if (std::fabs(postAmpMeter.lastDb - postAmpMeter.sentDb) >= 0.5f) {
      postAmpMeter.sentDb = postAmpMeter.lastDb;
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.postAmpDb);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, postAmpMeter.lastDb);
      lv2_atom_forge_pop(&forge, &frame);
    }
  }
}

void Plugin::runModel(size_t stage, NeuralAudio::NeuralModel* model,
                      float* samples, size_t count, double domainRate,
                      bool upstreamNonlinear, float* busDbu,
                      bool hasDownstreamAmp) noexcept {
  const double modelRate = model->GetSampleRate();
  const double effectiveModelRate = modelRate > 0.0 ? modelRate : 48000.0;
  const bool autoBandLimit = !modelBandLimitOn && upstreamNonlinear;
  modelBandLimit[stage].process(
      samples, count, domainRate, effectiveModelRate,
      modelBandLimitOn || autoBandLimit,
      autoBandLimit ? ModelBandLimit::autoInterStageParams(effectiveModelRate)
                    : modelBandLimitParams);

  const bool isPedalStage = (stage == stageIndex(Stage::Pedal) ||
                             stage == stageIndex(Stage::Pedal2) ||
                             stage == stageIndex(Stage::Pedal3));
  const bool isAmpStage = (stage == stageIndex(Stage::Amp));

  float preDb = model->GetRecommendedInputDBAdjustment();
  float postDb = model->GetRecommendedOutputDBAdjustment();
  if (busDbu && (isPedalStage || isAmpStage)) {
    if (model->HasModelInputLevelDBu() ||
        std::fabs(*busDbu - EngineMode::kDefaultInputCalibrationDbu) > 1.0e-4f) {
      preDb = std::clamp(*busDbu - model->GetModelInputLevelDBu(), -24.0f, 24.0f);
    }
    if (isPedalStage && hasDownstreamAmp &&
        (model->HasModelOutputLevelDBu() || model->HasModelInputLevelDBu())) {
      // Preserve true pedal boost/cut into the amp instead of loudness-normalizing
      // the pedal output to -18 dBFS RMS.
      postDb = 0.0f;
      *busDbu = model->HasModelOutputLevelDBu()
          ? model->GetModelOutputLevelDBu()
          : model->GetModelInputLevelDBu();
    }
  }

  const float pre = modelInputGainCache[stage].get(preDb, blockRounding);
  if (pre != 1.0f)
    for (size_t i = 0; i < count; ++i) samples[i] *= pre;
  // Cab B may already be running on a different executor. Only the callback's
  // serial stages own the phase pool, including independently oversampled Cab A.
  if (polyphaseWorker && stage != stageIndex(Stage::Cab2)) {
    polyphaseWorker->setDeadline(cabinetDeadlineTicks);
    polyphaseWorker->process(model, samples, samples, count);
  } else {
    model->Process(samples, samples, count);
  }
  const float post = modelOutputGainCache[stage].get(postDb, blockRounding);
  if (post != 1.0f)
    for (size_t i = 0; i < count; ++i) samples[i] *= post;
  if (std::fabs(stageDcRate[stage] - domainRate) > 0.5) {
    stageDc[stage].setRate(domainRate);
    stageDc[stage].reset();
    stageDcRate[stage] = domainRate;
  }
  for (size_t i = 0; i < count; ++i)
    samples[i] = stageDc[stage].process(samples[i]);
}

uint32_t Plugin::processTrueCab(size_t stage, float* samples, uint32_t count,
                               int factor, double baseRateOverride) noexcept {
  const double baseRate = baseRateOverride > 0.0 ? baseRateOverride : sampleRate;
  const size_t levels = cascadeLevels(factor);
  float* bufs[2] = {osScratch[stage].data(), osScratch2[stage].data()};
  size_t n = osUp[stage][0].process(samples, count, bufs[0]);
  for (size_t level = 1; level < levels && n > 0; ++level)
    n = osUp[stage][level].process(bufs[(level - 1) % 2], n,
                                   bufs[level % 2]);
  float* domain = bufs[(levels - 1) % 2];
  if (n == 0 || n + 64 > osScratch[stage].size()) return count;
  runModel(stage, models[stage], domain, n, baseRate * factor, cabUpstreamNonlinearActive);

  size_t back = n;
  const float* downInput = domain;
  for (size_t level = levels; level-- > 0;) {
    float* downOutput = level == 0 ? samples : bufs[(level - 1) % 2];
    back = osDown[stage][level].process(downInput, back, downOutput);
    downInput = downOutput;
  }
  if (back < count) {
    const float fill = back > 0 ? samples[back - 1] : samples[0];
    for (size_t i = back; i < count; ++i) samples[i] = fill;
  }
  return static_cast<uint32_t>(back);
}

void Plugin::processCabB(float* samples, uint32_t count) noexcept {
  constexpr size_t kCabB = stageIndex(Stage::Cab2);
  if (activeRateBundles[kCabB] != nullptr) {
    const int decimation = nativeDecimation(kCabB);
    const int factor = decimation == 0
        ? truePipelineFactor(osApplied[kCabB], sampleRate)
        : 1;
    runRationalStageDomain(kCabB, samples, count,
                           [this, decimation, factor](
                               float* midBuf, uint32_t m, double midRate) noexcept {
                             if (decimation > 1) {
                               runNativeDomain(kCabB, midBuf, m, decimation,
                                               [this](float* domain, uint32_t dm, double rate) noexcept {
                                                 runModel(kCabB, models[kCabB], domain, dm, rate, cabUpstreamNonlinearActive);
                                               }, midRate);
                             } else if (factor > 1) {
                               processTrueCab(kCabB, midBuf, m, factor, midRate);
                             } else {
                               runModel(kCabB, models[kCabB], midBuf, m, midRate, cabUpstreamNonlinearActive);
                             }
                           });
    return;
  }
  const int decimation = nativeDecimation(kCabB);
  if (decimation > 1) {
    runNativeDomain(kCabB, samples, count, decimation,
                    [this](float* domain, uint32_t m, double rate) noexcept {
                      runModel(kCabB, models[kCabB], domain, m, rate, cabUpstreamNonlinearActive);
                    });
    return;
  }
  const int factor = decimation == 0
      ? truePipelineFactor(osApplied[kCabB], sampleRate)
      : 1;
  if (factor > 1)
    processTrueCab(kCabB, samples, count, factor);
  else
    runModel(kCabB, models[kCabB], samples, count, sampleRate, cabUpstreamNonlinearActive);
}

void Plugin::parallelCabExtras(uint32_t& extraA, uint32_t& extraB) const noexcept {
  extraA = extraB = 0;
  auto stageExtra = [&](size_t stage) -> uint32_t {
    if (!models[stage] || irs[stage]) return 0;
    const int decimation = nativeDecimation(stage);
    if (const auto* rateBundle = activeRateBundles[stage]) {
      uint32_t total = rateBundle->rateLatencyFrames;
      if (decimation > 1) {
        total += static_cast<uint32_t>(std::lround(
            nativeLatencyFrames(decimation) * sampleRate / rateBundle->resampledBaseRate));
      } else if (decimation == 0) {
        const int factor = truePipelineFactor(osApplied[stage], sampleRate);
        if (factor > 1) {
          total += static_cast<uint32_t>(std::lround(
              cascadeLatencyFrames(factor) * sampleRate / rateBundle->resampledBaseRate));
        }
      }
      return total;
    }
    if (decimation > 1) return nativeLatencyFrames(decimation);
    if (decimation == 0) {
      const int factor = truePipelineFactor(osApplied[stage], sampleRate);
      if (factor > 1) return cascadeLatencyFrames(factor);
    }
    return 0;
  };
  if (appliedEnabled[2]) extraA = stageExtra(2);
  extraB = stageExtra(3);
}

// Everything after the serial NAM chain: the parallel cabinet pair, the cab
// trim and cuts, DC removal, post EQ, output trim, the click-safe transition
// fade, and the stereo effects. Runs in maxBufferSize slices on internal
// stereo buffers, so the two output ports may alias.
void Plugin::resolveSpeakerProfiles(int& desiredA, int& desiredB) const noexcept {
  const float rawPortA = portValue(ports.speaker_profile, 0.0f);
  const int rawSpeakerA = std::isfinite(rawPortA)
      ? SpeakerDynamics::clampProfile(static_cast<int>(std::clamp(
            rawPortA, 0.0f, static_cast<float>(SpeakerDynamics::kProfileCount - 1)) + 0.5f))
      : SpeakerDynamics::kCaptured;
  const float rawPortB = portValue(ports.speaker_profile_b, kSpeakerProfileBDefault);
  const int rawSpeakerB = std::isfinite(rawPortB)
      ? SpeakerDynamics::clampProfileB(static_cast<int>(std::clamp(
            rawPortB, 0.0f, static_cast<float>(SpeakerDynamics::kProfileBCount - 1)) + 0.5f))
      : SpeakerDynamics::kMatchCabA;
  const bool cabAActive = appliedEnabled[2] && (models[2] || irs[2]);
  const bool cabBActive = appliedEnabled[3] && (models[3] || irs[3]);
  desiredA = rawSpeakerA;
  if (desiredA == SpeakerDynamics::kAuto) {
    desiredA = SpeakerDynamics::profileFromCabPath(modelPaths[2].c_str());
    if (cabBActive && !modelPaths[3].empty() && !cabAActive)
      desiredA = SpeakerDynamics::profileFromCabPath(modelPaths[3].c_str());
  }
  desiredB = desiredA;
  if (cabBActive) {
    if (rawSpeakerB == SpeakerDynamics::kAuto ||
        (rawSpeakerB == SpeakerDynamics::kMatchCabA &&
         rawSpeakerA == SpeakerDynamics::kAuto)) {
      desiredB = SpeakerDynamics::profileFromCabPath(modelPaths[3].c_str());
    } else if (rawSpeakerB != SpeakerDynamics::kMatchCabA) {
      desiredB = rawSpeakerB;
    }
  }
}

PinBands Plugin::pinBands(PinEqPane pane) const noexcept {
  return readPinBands(pane, [&](uint32_t port) {
    return portValue(ports.pin_eq[port - kPinEqFirstPort], pinEqDefault(port));
  });
}

void Plugin::processPostChain(float* mono, uint32_t count, bool cabInChain,
                              bool modelProcessed, const bool* desiredEnabled,
                              uint32_t cabBPreparedFrames) noexcept {
  const auto& enabled = appliedEnabled;
  const auto rackOn = [&](Rack rack) { return appliedRacks[static_cast<size_t>(rack)]; };
  const bool consoleOn = rackOn(Rack::CabConsole);
  const bool spatialOn = rackOn(Rack::Spatial);
  const bool reverbOn = rackOn(Rack::Reverb);
  const bool ampActive = enabled[stageIndex(Stage::Amp)] && models[stageIndex(Stage::Amp)];
  const bool cabAActive = enabled[2] && (models[2] || irs[2]);
  const bool parallelCabs = enabled[3] && (models[3] || irs[3]);
  const bool splitDualSpeaker = cabAActive && parallelCabs && (speakerApplied != speakerBApplied);
  const bool splitFallbackInPost = ampActive && splitDualSpeaker && rackOn(Rack::Speaker);
  const PinBands spkPinBands = splitFallbackInPost ? pinBands(PinEqPane::Speaker) : PinBands{};
  const float spkDrive = *ports.speaker_drive;
  const float spkComp = *ports.speaker_compression;
  const float spkThump = *ports.speaker_thump;
  const float spkRes = *ports.speaker_resonance;
  const float spkDamping = rackOn(Rack::Power) ? *ports.negative_feedback * 0.01f : 0.0f;
  const float spkDynDamping = static_cast<float>(ampAdvanced.lastDynamicDamping());
  cabUpstreamNonlinearActive = modelProcessed;
  const PinBands consolePinBands = pinBands(PinEqPane::CabConsole);
  const int norm = decodeIrNormalization(*ports.ir_normalization);
  const uint32_t sliceMax = static_cast<uint32_t>(std::max(1, maxBufferSize));
  const float rawWidth = portValue(ports.stereo_width, 0.0f);
  const float widthTarget = std::isfinite(rawWidth)
      ? std::max(0.0f, std::min(1.0f, rawWidth * 0.01f)) : 0.0f;
  const float rawCab2Db = portValue(ports.cab2_level, 0.0f);
  const float cab2LevelTarget = rawCab2Db <= -23.95f ? 0.0f : cab2GainCache.get(rawCab2Db, blockRounding);
  const float glide10 = rateCache.glide10;
  const float chunkGlide = rateCache.chunkGlide;
  const float rawOutputDb = *ports.output_level;
  const float desiredOutput = rawOutputDb <= -19.95f ? 0.0f : outputGainCache.get(rawOutputDb, blockRounding);
  const float rawCabDb = *ports.cab_level;
  const float targetCab = rawCabDb <= -23.95f ? 0.0f : cabGainCache.get(rawCabDb, blockRounding);
  const float rawDelayMs = portValue(ports.cab2_delay, 0.0f);
  const float safeDelayMs = std::isfinite(rawDelayMs)
      ? std::max(-10.0f, std::min(10.0f, rawDelayMs)) : 0.0f;
  const float alignmentMs = consoleOn ? safeDelayMs : 0.0f;
  const float polarityTarget = portValue(ports.cab2_polarity, 0.0f) >= 0.5f
      ? -1.0f : 1.0f;
  const uint32_t fadeSamples = std::max<uint32_t>(1,
      static_cast<uint32_t>(std::lround(sampleRate * 0.005)));
  const auto computeDualCabShelfTargets = [&](
      bool activeConsole, bool activeSpatial, bool activeCenterBlend,
      bool activeParallel, bool activeHaveA, bool activeHaveB,
      float gainA, float gainB, float effPolarity, float widthNorm,
      float& outL, float& outR) noexcept {
    if (!(activeParallel && activeHaveA && activeHaveB)) {
      outL = outR = 0.0f;
      return;
    }
    const float activeAlignMs = activeConsole ? safeDelayMs : 0.0f;
    const WavIR* irAL = irs[2];
    const WavIR* irAR = irsRight[2] ? irsRight[2] : irs[2];
    const WavIR* irBL = irs[3];
    const WavIR* irBR = irsRight[3] ? irsRight[3] : irs[3];
    const bool cabEnh = (upgradesApplied & EngineMode::kUpgradeCabMasterAndDither) != 0u;
    const float rawRhoL = WavIR::lowBandCoherence(irAL, irBL, activeAlignMs, cabEnh);
    const float rawRhoR = (irAR == irAL && irBR == irBL)
        ? rawRhoL : WavIR::lowBandCoherence(irAR, irBR, activeAlignMs, cabEnh);
    const float rhoPosL = std::max(0.0f, effPolarity * rawRhoL);
    const float rhoPosR = std::max(0.0f, effPolarity * rawRhoR);

    float uL = 0.0f, vL = 0.0f, uR = 0.0f, vR = 0.0f;
    if (activeSpatial && activeCenterBlend) {
      constexpr float kBlend = 0.7071067811865475f;  // sqrt(0.5)
      uL = uR = gainA * kBlend;
      vL = vR = gainB * kBlend;
    } else {
      widthGainCache.configure(activeSpatial ? widthNorm : 0.0f, blockRounding);
      uL = gainA * widthGainCache.near;
      vL = gainB * widthGainCache.far;
      uR = gainA * widthGainCache.far;
      vR = gainB * widthGainCache.near;
    }
    const auto coherentShelfDb = [](float u, float v, float rhoPos) noexcept {
      const float powerSum = u * u + v * v;
      if (powerSum <= 1.0e-12f || u <= 1.0e-6f || v <= 1.0e-6f || rhoPos <= 1.0e-6f)
        return 0.0f;
      const float ratio = std::sqrt(1.0f + (2.0f * u * v * rhoPos) / powerSum);
      return -20.0f * std::log10(ratio);
    };
    outL = coherentShelfDb(uL, vL, rhoPosL);
    outR = (uR == uL && vR == vL && rhoPosR == rhoPosL)
        ? outL : coherentShelfDb(uR, vR, rhoPosR);
  };
  bool commitRequested = false;
  bool cabProcessedAny = cabInChain;

  if (!parallelCabs && cab2AlignActive) {
    cab2Align.reset();
    cab2AlignActive = false;
  }
  if (!parallelCabs) smoothedCab2Polarity = polarityTarget;

  for (uint32_t off = 0; off < count; off += sliceMax) {
    const uint32_t n = std::min(sliceMax, count - off);
    float* L = postL.data();
    float* R = postR.data();
    std::memcpy(L, mono + off, n * sizeof(float));
    bool cabProcessed = cabInChain;
    bool haveA = cabInChain;
    bool stereoA = false;
    if (parallelCabs) std::memcpy(preCab.data(), L, n * sizeof(float));

    const bool cabBPreparedSlice =
        splitDualSpeaker && rackOn(Rack::Speaker) && (off + n <= cabBPreparedFrames);
    const float* cabBSource = cabBPreparedSlice ? (cabBChain.data() + off) : preCab.data();
    struct CabJob {
      Plugin* plugin;
      float* samples;
      uint32_t count;
      bool applySpeakerB;
      int speakerBProfile;
      float drive, comp, thump, resonance, damping, dynDamping;
      PinBands pinBands;
    } job{this, cabBL.data(), n, !cabBPreparedSlice && splitFallbackInPost, speakerBApplied,
          spkDrive, spkComp, spkThump, spkRes, spkDamping, spkDynDamping, spkPinBands};
    bool cabBDispatched = false;
    if (cabinetWorker && parallelCabs && enabled[2] && models[2] && !irs[2] &&
        models[3] && !irs[3]) {
      std::memcpy(job.samples, cabBSource, n * sizeof(float));
      cabBDispatched = cabinetWorker->submit([](void* context) noexcept {
        auto& j = *static_cast<CabJob*>(context);
        if (j.applySpeakerB) {
          j.plugin->speakerDynamicsB.setDynamicDampingScale(j.dynDamping);
          j.plugin->speakerDynamicsB.process(j.samples, j.count, j.plugin->sampleRate,
              j.speakerBProfile, j.drive, j.comp, j.thump, j.resonance, j.damping);
          float* ch[1] = {j.samples};
          j.plugin->speakerPinsB.process(ch, 1, j.count, j.plugin->sampleRate, j.pinBands);
        }
        j.plugin->processCabB(j.samples, j.count);
      }, &job, cabinetDeadlineTicks);
    }

    uint32_t extraA = 0, extraB = 0;
    parallelCabExtras(extraA, extraB);

    if (!cabBPreparedSlice && splitFallbackInPost) {
      speakerDynamics.setDynamicDampingScale(spkDynDamping);
      speakerDynamics.process(L, n, sampleRate, speakerApplied,
                              spkDrive, spkComp, spkThump, spkRes, spkDamping);
      float* ch[1] = {L};
      speakerPins.process(ch, 1, n, sampleRate, spkPinBands);
    }

    if (enabled[2]) {
      if (irs[2]) {
        if (irsRight[2]) {
          std::memcpy(R, L, n * sizeof(float));
          irsRight[2]->process(R, n, norm);
          stereoA = true;
        }
        irs[2]->process(L, n, norm);
        cabProcessed = true;
      } else if (models[2] && parallelCabs) {
        // Run Cab A in its True oversampled, rational-resampled, or native-rate domain.
        const int decimation = nativeDecimation(2);
        const int factor = decimation == 0 ? truePipelineFactor(osApplied[2], sampleRate) : 1;
        if (activeRateBundles[2] != nullptr) {
          runRationalStageDomain(2, L, n,
                                 [this, decimation, factor](
                                     float* midBuf, uint32_t m, double midRate) noexcept {
                                   if (decimation > 1) {
                                     runNativeDomain(2, midBuf, m, decimation,
                                                     [this](float* domain, uint32_t dm, double rate) noexcept {
                                                       runModel(2, models[2], domain, dm, rate, cabUpstreamNonlinearActive);
                                                     }, midRate);
                                   } else if (factor > 1) {
                                     processTrueCab(2, midBuf, m, factor, midRate);
                                   } else {
                                     runModel(2, models[2], midBuf, m, midRate, cabUpstreamNonlinearActive);
                                   }
                                 });
        } else if (decimation > 1) {
          runNativeDomain(2, L, n, decimation,
                          [this](float* domain, uint32_t m, double rate) noexcept {
                            runModel(2, models[2], domain, m, rate, cabUpstreamNonlinearActive);
                          });
        } else if (factor > 1) {
          processTrueCab(2, L, n, factor);
        } else {
          runModel(2, models[2], L, n, sampleRate, cabUpstreamNonlinearActive);
        }
        cabProcessed = true;
      }
      haveA = cabProcessed;
    }
    if (!stereoA) std::memcpy(R, L, n * sizeof(float));
    if (haveA && consoleOn) {
      for (uint32_t i = 0; i < n; ++i) {
        smoothedCabLevel += (targetCab - smoothedCabLevel) * glide10;
        L[i] *= smoothedCabLevel;
        R[i] *= smoothedCabLevel;
      }
    }
    if (haveA && parallelCabs) {
      // Delay either capture without subtracting its own converter latency
      // from the other branch's compensation. Zero-delay calls maintain
      // history for sign flips.
      const float cabADomainDelayMs = extraB > extraA
          ? static_cast<float>(1000.0 * (extraB - extraA) / sampleRate) : 0.0f;
      if (!cabAlignActive) cabAlign.armFadeIn();
      cabAlign.process(L, R, n, std::max(-alignmentMs, 0.0f) + cabADomainDelayMs);
      cabAlignActive = true;
    } else if (cabAlignActive) {
      cabAlign.reset();
      cabAlignActive = false;
    }

    bool haveB = false;
    if (parallelCabs) {
      float* BL = cabBL.data();
      float* BR = cabBR.data();
      if (!cabBDispatched) {
        std::memcpy(BL, cabBSource, n * sizeof(float));
        if (!cabBPreparedSlice && splitFallbackInPost) {
          speakerDynamicsB.setDynamicDampingScale(spkDynDamping);
          speakerDynamicsB.process(BL, n, sampleRate, speakerBApplied,
                                   spkDrive, spkComp, spkThump, spkRes, spkDamping);
          float* ch[1] = {BL};
          speakerPinsB.process(ch, 1, n, sampleRate, spkPinBands);
        }
      }
      if (irs[3]) {
        if (irsRight[3]) {
          std::memcpy(BR, BL, n * sizeof(float));
          irsRight[3]->process(BR, n, norm);
        }
        irs[3]->process(BL, n, norm);
        if (!irsRight[3]) std::memcpy(BR, BL, n * sizeof(float));
      } else {
        // Always finish the published job before touching B, switching models,
        // or leaving this slice. A timeout cannot safely retry recurrent DSP.
        if (cabBDispatched) cabinetWorker->wait();
        else processCabB(BL, n);
        std::memcpy(BR, BL, n * sizeof(float));
      }
      const float domainDelayMs = haveA && extraA > extraB
          ? static_cast<float>(1000.0 * (extraA - extraB) / sampleRate) : 0.0f;
      if (!cab2AlignActive) cab2Align.armFadeIn();
      cab2Align.process(BL, BR, n,
                        std::max(alignmentMs, 0.0f) + domainDelayMs);
      cab2AlignActive = true;
      if (consoleOn) for (uint32_t i = 0; i < n; ++i) {
        smoothedCab2Level += (cab2LevelTarget - smoothedCab2Level) * glide10;
        // Snap above float-rounding stalls so equal captures can fully cancel
        // and returning to normal restores an exact +1 gain.
        glideValue(smoothedCab2Polarity, polarityTarget, glide10, 1.0e-3f);
        const float cabBGain = smoothedCab2Level * smoothedCab2Polarity;
        BL[i] *= cabBGain;
        BR[i] *= cabBGain;
      }
      haveB = true;
      cabProcessed = true;
    }

    const bool stereoB = parallelCabs && irs[3] && irsRight[3];
    const auto applySingleStereoWidth = [&](bool isStereo) noexcept {
      if (isStereo) {
        if (smoothedWidth == widthTarget && smoothedWidth <= 0.0f) return;
        for (uint32_t i = 0; i < n; ++i) {
          smoothedWidth += (widthTarget - smoothedWidth) * glide10;
          if (std::fabs(widthTarget - smoothedWidth) < 1.0e-4f) smoothedWidth = widthTarget;
          applySingleStereoWidthSample(L[i], R[i], smoothedWidth);
        }
      } else {
        for (uint32_t i = 0; i < n; ++i) {
          smoothedWidth += (widthTarget - smoothedWidth) * glide10;
          if (std::fabs(widthTarget - smoothedWidth) < 1.0e-4f) smoothedWidth = widthTarget;
        }
      }
    };

    // Width: in A/B Split mode, equal-power spread between cabinet A (left) and
    // cabinet B (right). In Centered Blend mode, both L and R preserve the full
    // A + B tonal blend while Dome 90-degree phase dispersion adds mono-safe
    // stereo width. For single stereo IRs, M/S width scales Side cleanly with
    // exact mono-sum invariance and bit-exact 0% passthrough.
    if (!spatialOn) {
      // Cabinet routing remains active, without mono collapse or width panning.
      if (haveA && haveB) {
        const float gain = std::sqrt(0.5f);
        for (uint32_t i = 0; i < n; ++i) {
          L[i] = (L[i] + cabBL[i]) * gain;
          R[i] = (R[i] + cabBR[i]) * gain;
        }
      } else if (haveB) {
        std::memcpy(L, cabBL.data(), n * sizeof(float));
        std::memcpy(R, cabBR.data(), n * sizeof(float));
      }
    } else if (haveA && haveB && centerBlendApplied) {
      const float* BL = cabBL.data();
      const float* BR = cabBR.data();
      const float blendGain = std::sqrt(0.5f);
      for (uint32_t i = 0; i < n; ++i) {
        smoothedWidth += (widthTarget - smoothedWidth) * glide10;
        if (std::fabs(widthTarget - smoothedWidth) < 1.0e-4f) smoothedWidth = widthTarget;
        const float mixL = (L[i] + BL[i]) * blendGain;
        const float mixR = (R[i] + BR[i]) * blendGain;
        centerStereoizer.processSample(mixL, mixR, smoothedWidth, L[i], R[i]);
      }
    } else if (haveA && haveB && smoothedWidth == widthTarget) {
      // Once settled, the original smoother is a no-op. Use one exact gain
      // pair for the slice rather than rechecking Width for every sample.
      widthGainCache.configure(smoothedWidth, blockRounding);
      const float gainNear = widthGainCache.near;
      const float gainFar = widthGainCache.far;
      for (uint32_t i = 0; i < n; ++i) {
        const float outL = L[i] * gainNear + cabBL[i] * gainFar;
        const float outR = R[i] * gainFar + cabBR[i] * gainNear;
        L[i] = outL;
        R[i] = outR;
      }
    } else if (haveA && haveB) {
      const float* BL = cabBL.data();
      const float* BR = cabBR.data();
      for (uint32_t i = 0; i < n; ++i) {
        smoothedWidth += (widthTarget - smoothedWidth) * glide10;
        if (std::fabs(widthTarget - smoothedWidth) < 1.0e-4f) smoothedWidth = widthTarget;
        widthGainCache.configure(smoothedWidth, blockRounding);
        const float gainNear = widthGainCache.near;
        const float gainFar = widthGainCache.far;
        const float outL = L[i] * gainNear + BL[i] * gainFar;
        const float outR = R[i] * gainFar + BR[i] * gainNear;
        L[i] = outL;
        R[i] = outR;
      }
    } else if (haveB) {
      const float* BL = cabBL.data();
      const float* BR = cabBR.data();
      for (uint32_t i = 0; i < n; ++i) {
        L[i] = BL[i];
        R[i] = BR[i];
      }
      applySingleStereoWidth(stereoB);
    } else {
      applySingleStereoWidth(haveA && stereoA);
    }

    // Two cabinets add low-end buildup proportional to their actual < 210 Hz
    // phase correlation (accounting for IR phase/polarity, signed alignment
    // delay, polarity switch, and pan/blend weights). Decorrelated or opposite-
    // polarity pairs have zero coherent buildup to compensate.
    if (haveA && haveB) {
      const float gainA = consoleOn ? smoothedCabLevel : 1.0f;
      const float gainB = consoleOn ? smoothedCab2Level : 1.0f;
      const float effPolarity = consoleOn ? smoothedCab2Polarity : 1.0f;
      float shelfTargetL = 0.0f, shelfTargetR = 0.0f;
      computeDualCabShelfTargets(consoleOn, spatialOn, centerBlendApplied,
                                 parallelCabs, haveA, haveB, gainA, gainB,
                                 effPolarity, smoothedWidth,
                                 shelfTargetL, shelfTargetR);
      for (uint32_t start = 0; start < n; start += kEqChunk) {
        const uint32_t m = std::min<uint32_t>(kEqChunk, n - start);
        glideValue(smoothedDualCabShelfDb, shelfTargetL, chunkGlide, 0.005f);
        glideValue(smoothedDualCabShelfDbR, shelfTargetR, chunkGlide, 0.005f);
        if (smoothedDualCabShelfDb != appliedDualCabShelfDb) {
          if (smoothedDualCabShelfDb != 0.0f) {
            setLowShelf(dualCabShelf, smoothedDualCabShelfDb, kDualCabShelfHz, sampleRate);
          } else {
            dualCabShelf.reset();
          }
          appliedDualCabShelfDb = smoothedDualCabShelfDb;
        }
        if (smoothedDualCabShelfDbR != appliedDualCabShelfDbR) {
          if (smoothedDualCabShelfDbR != 0.0f) {
            if (smoothedDualCabShelfDbR == appliedDualCabShelfDb)
              copyCoefficients(dualCabShelfR, dualCabShelf);
            else
              setLowShelf(dualCabShelfR, smoothedDualCabShelfDbR, kDualCabShelfHz, sampleRate);
          } else {
            dualCabShelfR.reset();
          }
          appliedDualCabShelfDbR = smoothedDualCabShelfDbR;
        }
        if (smoothedDualCabShelfDb != 0.0f) {
          for (uint32_t i = start; i < start + m; ++i)
            L[i] = dualCabShelf.process(L[i]);
        }
        if (smoothedDualCabShelfDbR != 0.0f) {
          for (uint32_t i = start; i < start + m; ++i)
            R[i] = dualCabShelfR.process(R[i]);
        }
      }
    } else {
      dualCabShelf.reset();
      dualCabShelfR.reset();
      smoothedDualCabShelfDb = appliedDualCabShelfDb = 0.0f;
      smoothedDualCabShelfDbR = appliedDualCabShelfDbR = 0.0f;
    }

    if (cabProcessed && consoleOn) {
      cabProcessedAny = true;
      const float lowCutTarget = std::max(0.0f, *ports.cab_low_cut);
      const float highCutTarget = std::min(*ports.cab_high_cut,
                                           static_cast<float>(sampleRate * 0.45));
      const int lowCutSlope = clampCabCutSlope(portValue(ports.cab_low_cut_slope, kCabLowCutSlopeDefault));
      const int highCutSlope = clampCabCutSlope(portValue(ports.cab_high_cut_slope, kCabHighCutSlopeDefault));
      for (uint32_t start = 0; start < n; start += kEqChunk) {
        const uint32_t m = std::min<uint32_t>(kEqChunk, n - start);
        glideValue(smoothedLowCut, lowCutTarget, chunkGlide, 0.05f);
        glideValue(smoothedHighCut, highCutTarget, chunkGlide, 0.5f);
        const bool lowCutOn = smoothedLowCut >= 20.0f;
        const bool highCutOn = smoothedHighCut < 19990.0f;
        if (smoothedLowCut != appliedLowCut || lowCutSlope != appliedLowCutSlope) {
          if (lowCutOn) {
            const PinPassChain stages = pinPassStages(true, smoothedLowCut, lowCutSlope, sampleRate);
            assignCoefficients(cabLowCutEq, stages.stages[0]);
            copyCoefficients(cabLowCutEqR, cabLowCutEq);
            if (stages.count > 1) {
              if (appliedLowCutSlope <= kCabCutSlope12) {
                cabLowCutEq2.reset();
                cabLowCutEq2R.reset();
              }
              assignCoefficients(cabLowCutEq2, stages.stages[1]);
              copyCoefficients(cabLowCutEq2R, cabLowCutEq2);
            } else {
              cabLowCutEq2.reset();
              cabLowCutEq2R.reset();
            }
          } else {
            cabLowCutEq.reset(); cabLowCutEq2.reset();
            cabLowCutEqR.reset(); cabLowCutEq2R.reset();
          }
          appliedLowCut = smoothedLowCut;
          appliedLowCutSlope = lowCutSlope;
        }
        if (smoothedHighCut != appliedHighCut || highCutSlope != appliedHighCutSlope) {
          if (highCutOn) {
            const PinPassChain stages = pinPassStages(false, std::max(1000.0f, smoothedHighCut), highCutSlope, sampleRate);
            assignCoefficients(cabHighCutEq, stages.stages[0]);
            copyCoefficients(cabHighCutEqR, cabHighCutEq);
            if (stages.count > 1) {
              if (appliedHighCutSlope <= kCabCutSlope12) {
                cabHighCutEq2.reset();
                cabHighCutEq2R.reset();
              }
              assignCoefficients(cabHighCutEq2, stages.stages[1]);
              copyCoefficients(cabHighCutEq2R, cabHighCutEq2);
            } else {
              cabHighCutEq2.reset();
              cabHighCutEq2R.reset();
            }
          } else {
            cabHighCutEq.reset(); cabHighCutEq2.reset();
            cabHighCutEqR.reset(); cabHighCutEq2R.reset();
          }
          appliedHighCut = smoothedHighCut;
          appliedHighCutSlope = highCutSlope;
        }
        if (!lowCutOn && !highCutOn) continue;
        const bool lowCut2 = lowCutOn && lowCutSlope != kCabCutSlope12;
        const bool highCut2 = highCutOn && highCutSlope != kCabCutSlope12;
        for (uint32_t i = start; i < start + m; ++i) {
          double l = L[i];
          double r = R[i];
          if (lowCutOn) {
            l = cabLowCutEq.processSample(l);
            r = cabLowCutEqR.processSample(r);
            if (lowCut2) {
              l = cabLowCutEq2.processSample(l);
              r = cabLowCutEq2R.processSample(r);
            }
          }
          if (highCutOn) {
            l = cabHighCutEq.processSample(l);
            r = cabHighCutEqR.processSample(r);
            if (highCut2) {
              l = cabHighCutEq2.processSample(l);
              r = cabHighCutEq2R.processSample(r);
            }
          }
          L[i] = static_cast<float>(l);
          R[i] = static_cast<float>(r);
        }
      }
      float* channels[2] = {L, R};
      consolePins.process(channels, 2, n, sampleRate, consolePinBands);
    } else {
      consolePins.reset();
      cabLowCutEq.reset(); cabLowCutEq2.reset();
      cabHighCutEq.reset(); cabHighCutEq2.reset();
      cabLowCutEqR.reset(); cabLowCutEq2R.reset();
      cabHighCutEqR.reset(); cabHighCutEq2R.reset();
      appliedLowCut = appliedHighCut = -1.0f;
      appliedLowCutSlope = appliedHighCutSlope = -1;
    }

    if (modelProcessed) {
      for (uint32_t i = 0; i < n; ++i) {
        L[i] = dcBlocker.process(L[i]);
        R[i] = dcBlockerR.process(R[i]);
      }
    } else {
      dcBlocker.reset();
      dcBlockerR.reset();
    }

    const bool multibandTone = portValue(ports.tone_eq[0], 0.0f) >= 0.5f;
    const ToneEqBands toneBands = readToneEqBands([&](uint32_t port) {
      const uint32_t index = port - kToneEqModePort;
      return portValue(ports.tone_eq[index], toneEqDefault(kToneEqModePort + index));
    });
    // Glide the inactive EQ to flat while retaining its recalled control values.
    for (uint32_t start = 0; start < n; start += kEqChunk) {
      const uint32_t m = std::min<uint32_t>(kEqChunk, n - start);
      glideValue(smoothedBass, multibandTone ? 0.0f : *ports.bass, chunkGlide, 0.005f);
      glideValue(smoothedMid, multibandTone ? 0.0f : *ports.mid, chunkGlide, 0.005f);
      glideValue(smoothedTreble, multibandTone ? 0.0f : *ports.treble, chunkGlide, 0.005f);
      const bool bassOn = smoothedBass != 0.0f;
      const bool midOn = smoothedMid != 0.0f;
      const bool trebleOn = smoothedTreble != 0.0f;
      if (smoothedBass != appliedBass) {
        if (bassOn) { setLowShelf(bassEq, smoothedBass, 150.0f, sampleRate); copyCoefficients(bassEqR, bassEq); }
        else { bassEq.reset(); bassEqR.reset(); }
        appliedBass = smoothedBass;
      }
      if (smoothedMid != appliedMid) {
        if (midOn) { setPeaking(midEq, smoothedMid, 700.0f, sampleRate); copyCoefficients(midEqR, midEq); }
        else { midEq.reset(); midEqR.reset(); }
        appliedMid = smoothedMid;
      }
      if (smoothedTreble != appliedTreble) {
        if (trebleOn) { setHighShelf(trebleEq, smoothedTreble, 3000.0f, sampleRate); copyCoefficients(trebleEqR, trebleEq); }
        else { trebleEq.reset(); trebleEqR.reset(); }
        appliedTreble = smoothedTreble;
      }
      if (!bassOn && !midOn && !trebleOn) continue;
      for (uint32_t i = start; i < start + m; ++i) {
        double l = L[i], r = R[i];
        if (bassOn) { l = bassEq.processSample(l); r = bassEqR.processSample(r); }
        if (midOn) { l = midEq.processSample(l); r = midEqR.processSample(r); }
        if (trebleOn) { l = trebleEq.processSample(l); r = trebleEqR.processSample(r); }
        L[i] = static_cast<float>(l);
        R[i] = static_cast<float>(r);
      }
    }

    auto activeToneBands = toneBands;
    if (!multibandTone) for (auto& band : activeToneBands) band.shape = kPinOff;
    float* toneChannels[2] = {L, R};
    tonePins.process(toneChannels, 2, n, sampleRate, activeToneBands);

    float gain = smoothedOutputLevel;
    for (uint32_t i = 0; i < n; ++i) {
      gain = std::fabs(desiredOutput - gain) > kSmoothEpsilon
               ? gain + (desiredOutput - gain) * trimSmoothCoeff
               : desiredOutput;
      L[i] *= gain;
      R[i] *= gain;
    }
    smoothedOutputLevel = gain;

    const auto processEffects = [&] {
      postCompressor.process(L, R, n, portValue(ports.post_compressor, 0.0f),
                             portValue(ports.post_compressor_attack, 8.0f),
                             portValue(ports.post_compressor_release, 120.0f),
                             portValue(ports.post_compressor_enabled, 1.0f) >= 0.5f,
                             (upgradesApplied & EngineMode::kUpgradeCompressors) != 0u);
      if (rackOn(Rack::Delay))
        delayFx.process(L, R, n, portValue(ports.delay_time, 400.0f),
                        portValue(ports.delay_feedback, 35.0f),
                        portValue(ports.delay_damping, 40.0f),
                        portValue(ports.delay_mix, 0.0f));
      reverbFx.process(L, R, n, *ports.room, portValue(ports.reverb_mix, 0.0f),
                       portValue(ports.reverb_decay, 50.0f),
                       portValue(ports.reverb_size, 50.0f),
                       portValue(ports.reverb_damping, 50.0f),
                       portValue(ports.reverb_predelay, 10.0f),
                       spatialOn, reverbOn);
    };
    // Rack switches fade the wet output too; model switches retain FX tails.
    if (rackTransitionActive) processEffects();

    // Click-safe model/domain transition: a 5 ms equal-power fade on each
    // side. The pointer swap itself happens once, after the whole call.
    if (commitRequested) {
      std::memset(L, 0, n * sizeof(float));
      std::memset(R, 0, n * sizeof(float));
    } else if (transitionPhase != TransitionPhase::Steady) {
      for (uint32_t i = 0; i < n; ++i) {
        if (transitionPhase == TransitionPhase::FadeOut) {
          const float t = std::min(1.0f,
              static_cast<float>(transitionPosition) / fadeSamples);
          transitionGain = std::cos(0.5f * static_cast<float>(kPi) * t);
          if (transitionPosition < fadeSamples) ++transitionPosition;
          else commitRequested = true;
        } else {
          const float t = std::min(1.0f,
              static_cast<float>(transitionPosition) / fadeSamples);
          transitionGain = std::sin(0.5f * static_cast<float>(kPi) * t);
          if (transitionPosition < fadeSamples) {
            ++transitionPosition;
          } else {
            transitionGain = 1.0f;
            transitionPhase = TransitionPhase::Steady;
          }
        }
        L[i] *= transitionGain;
        R[i] *= transitionGain;
        if (commitRequested) {
          transitionGain = 0.0f;
          for (uint32_t j = i + 1; j < n; ++j) L[j] = R[j] = 0.0f;
          break;
        }
      }
    }

    if (!rackTransitionActive) processEffects();

    std::memcpy(ports.audio_out + off, L, n * sizeof(float));
    std::memcpy(ports.audio_out_r + off, R, n * sizeof(float));
  }
  (void)cabProcessedAny;

  // Reference audio is deliberately after the guitar's output trim so silent
  // tuning can mute the instrument while leaving the explicitly enabled tone audible.
  if (tunerToneSamplesLeft || tunerToneGain > 1e-7f) {
    const float coefficient = (float)(1 - std::exp(-1 / (sampleRate * .010)));
    for (uint32_t i = 0; i < count; ++i) {
      const float target = tunerToneSamplesLeft && *ports.tuner_enable >= .5f ? tunerToneTargetGain : 0;
      if (tunerToneSamplesLeft) --tunerToneSamplesLeft;
      tunerToneGain += coefficient * (target - tunerToneGain);
      const float tone = tunerToneGain * (float)std::sin(tunerTonePhase);
      tunerTonePhase += 6.283185307179586 * tunerToneHz / sampleRate;
      if (tunerTonePhase >= 6.283185307179586) tunerTonePhase -= 6.283185307179586;
      ports.audio_out[i] += tone; ports.audio_out_r[i] += tone;
    }
    if (tunerToneGain < 1e-7f) tunerToneGain = 0;
  }

  // Metronome clicks are mixed post-output-trim so they remain audible while
  // practicing or when the guitar is muted in the tuner.
  {
    int beatIndex = -1;
    if (metronome.processAdd(ports.audio_out, ports.audio_out_r, count, &beatIndex)) {
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.metronomeBeat);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, (float)beatIndex);
      lv2_atom_forge_pop(&forge, &frame);
    }
  }

  // Final balance and linked peak limiting, including FX tails/reference tone.
  // A rate-adapted session applies them after the output converter instead.
  if (!hostRateAdapted) {
    const float reduction = masterOutput.process(ports.audio_out, ports.audio_out_r, count,
        portValue(ports.output_ceiling, 0.0f), portValue(ports.output_balance, 0.0f),
        (upgradesApplied & EngineMode::kUpgradeCabMasterAndDither) != 0u);
    if (ports.output_reduction) *ports.output_reduction = reduction;
  }

  // ---- Master output level meter (post-effects, final output) ----
  {
    float peak = 0.0f;
    for (uint32_t i = 0; i < count; ++i) {
      const float a = std::fabs(ports.audio_out[i]);
      const float b = std::fabs(ports.audio_out_r[i]);
      if (a > peak) peak = a;
      if (b > peak) peak = b;
    }
    if (hostRateAdapted) {
      // The ceiling runs after this meter, so the meter applies its limit.
      const float ceilingDb = portValue(ports.output_ceiling, 0.0f);
      if (std::isfinite(ceilingDb) && ceilingDb < 0.0f)
        peak = std::min(peak, std::pow(10.0f, std::max(ceilingDb, -24.0f) * 0.05f));
    }
    const float blockDb = peak > 1e-9f ? 20.0f * std::log10(peak) : -120.0f;
    const float releasePerBlock = 20.0f * (float)count / (float)sampleRate;
    if (blockDb >= outMeter.lastDb)
      outMeter.lastDb = blockDb;
    else
      outMeter.lastDb = std::max(blockDb, outMeter.lastDb - releasePerBlock);
    const bool isOutAttack = outMeter.lastDb > outMeter.sentDb;
    const float outThreshold = (isOutAttack && outMeter.lastDb > -3.0f) ? 0.1f
                             : isOutAttack ? 0.25f : 0.5f;
    if (std::fabs(outMeter.lastDb - outMeter.sentDb) >= outThreshold) {
      outMeter.sentDb = outMeter.lastDb;
      LV2_Atom_Forge_Frame frame;
      lv2_atom_forge_frame_time(&forge, 0);
      lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
      lv2_atom_forge_key(&forge, uris.patchProperty);
      lv2_atom_forge_urid(&forge, uris.outputDb);
      lv2_atom_forge_key(&forge, uris.patchValue);
      lv2_atom_forge_float(&forge, outMeter.lastDb);
      lv2_atom_forge_pop(&forge, &frame);
    }
  }

  if (commitRequested) {
    const bool preParallel = appliedEnabled[3] && (models[3] || irs[3]);
    const bool preHaveA = appliedEnabled[2] && (models[2] || irs[2]);
    const WavIR* preIr2 = irs[2];
    const WavIR* preIrR2 = irsRight[2];
    const WavIR* preIr3 = irs[3];
    const WavIR* preIrR3 = irsRight[3];
    bool shelfSnapNeeded = (centerBlendApplied != centerBlendRequested);
    commitPendingSwitches();
    appliedPedalOrder = desiredPedalOrder;
    // The output is silent at the commit, so the blend shelf and Dome
    // stereoizer restart from a clean history regardless of what each branch
    // carried into the fade.
    dualCabShelf.reset();
    dualCabShelfR.reset();
    centerStereoizer.reset();
    for (size_t st = 0; st < kStageCount; ++st) {
      if (appliedEnabled[st] != desiredEnabled[st] && (st == 2 || st == 3)) {
        if (irs[st]) irs[st]->reset();
        if (irsRight[st]) irsRight[st]->reset();
        if (st == 2 && !desiredEnabled[st] && cabAlignActive) {
          cabAlign.reset();
          cabAlignActive = false;
        }
        if (st == 3 && !desiredEnabled[st] && cab2AlignActive) {
          cab2Align.reset();
          cab2AlignActive = false;
        }
      }
      appliedEnabled[st] = desiredEnabled[st];
    }
    if (rackTransitionActive && appliedRacks != requestedRacks) {
      const auto changed = [&](Rack rack) {
        const size_t i = static_cast<size_t>(rack);
        return appliedRacks[i] != requestedRacks[i];
      };
      if (changed(Rack::Sculpt)) { ampAdvanced.resetPreAmp(); sculptPins.reset(); overdrive.reset(); }
      if (changed(Rack::Power)) {
        // Power owns the loop reset, not the unchanged Tube amount smoother.
        ampAdvanced.resetPostAmp(true);
        if (!requestedRacks[static_cast<size_t>(Rack::Power)]) {
          speakerDynamics.bypassDamping();
          speakerDynamicsB.bypassDamping();
        }
      }
      if (changed(Rack::Transformer)) { outputTransformer.reset(); transformerPins.reset(); }
      if (changed(Rack::Speaker)) {
        speakerDynamics.reset(); speakerPins.reset();
        speakerDynamicsB.reset(); speakerPinsB.reset();
        for (auto& down : splitSpeakerDown) down.reset();
      }
      if (changed(Rack::Delay)) delayFx.reset();
      if (changed(Rack::Reverb)) reverbFx.resetPlate();
      if (changed(Rack::Spatial)) reverbFx.resetRoom();
      if (changed(Rack::Spatial)) {
        smoothedWidth = widthTarget;
        centerStereoizer.reset();
        shelfSnapNeeded = true;
      }
      if (changed(Rack::CabConsole)) {
        // Alignment lines keep receiving audio while bypassed. Switch the
        // read delay at silence without discarding the already-filled history.
        cabAlign.primeNextDelay();
        cab2Align.primeNextDelay();
        smoothedCabLevel = targetCab;
        smoothedCab2Level = cab2LevelTarget;
        smoothedCab2Polarity = polarityTarget;
        cabLowCutEq.reset(); cabLowCutEq2.reset();
        cabLowCutEqR.reset(); cabLowCutEq2R.reset();
        cabHighCutEq.reset(); cabHighCutEq2.reset();
        cabHighCutEqR.reset(); cabHighCutEq2R.reset();
        smoothedLowCut = std::max(0.0f, *ports.cab_low_cut);
        smoothedHighCut = std::min(*ports.cab_high_cut, static_cast<float>(sampleRate * 0.45));
        appliedLowCut = appliedHighCut = -1.0f;
        appliedLowCutSlope = appliedHighCutSlope = -1;
        shelfSnapNeeded = true;
      }
      appliedRacks = requestedRacks;
    }
    if (transformerApplied != transformerRequested) {
      transformerApplied = transformerRequested;
      outputTransformer.reset();
    }
    resolveSpeakerProfiles(speakerRequested, speakerBRequested);
    if (speakerApplied != speakerRequested || speakerBApplied != speakerBRequested) {
      speakerApplied = speakerRequested;
      speakerBApplied = speakerBRequested;
      speakerDynamics.reset();
      speakerDynamicsB.reset();
      speakerPins.reset();
      speakerPinsB.reset();
      for (auto& down : splitSpeakerDown) down.reset();
    }
    // Tube type/bypass changes the curve at silence, not the shared Power state.
    // Its normalized supply envelope remains meaningful across tube curves.
    tubeApplied = tubeRequested;
    if (centerBlendApplied != centerBlendRequested) {
      centerBlendApplied = centerBlendRequested;
      centerStereoizer.reset();
    }
    if (std::fabs(calibrationDbuApplied - calibrationDbuRequested) > 1.0e-4f ||
        std::fabs(EngineMode::inputCalibrationDbu() - calibrationDbuRequested) > 1.0e-4f) {
      EngineMode::commitRequested();
      calibrationDbuApplied = EngineMode::inputCalibrationDbu();
    }
    if (upgradesApplied != upgradesRequested ||
        EngineMode::upgradesMask() != upgradesRequested) {
      const uint32_t prevUpgrades = upgradesApplied;
      EngineMode::commitRequested();
      upgradesApplied = EngineMode::upgradesMask();
      applyUpgradeTransitions(prevUpgrades ^ upgradesApplied, shelfSnapNeeded);
    }
    const bool postParallel = appliedEnabled[3] && (models[3] || irs[3]);
    const bool postHaveA = appliedEnabled[2] && (models[2] || irs[2]);
    if (shelfSnapNeeded || preParallel != postParallel || preHaveA != postHaveA ||
        preIr2 != irs[2] || preIrR2 != irsRight[2] || preIr3 != irs[3] || preIrR3 != irsRight[3]) {
      const bool postConsole = appliedRacks[static_cast<size_t>(Rack::CabConsole)];
      const bool postSpatial = appliedRacks[static_cast<size_t>(Rack::Spatial)];
      const float postGainA = postConsole ? smoothedCabLevel : 1.0f;
      const float postGainB = postConsole ? smoothedCab2Level : 1.0f;
      const float postPolarity = postConsole ? smoothedCab2Polarity : 1.0f;
      float shelfL = 0.0f, shelfR = 0.0f;
      computeDualCabShelfTargets(postConsole, postSpatial, centerBlendApplied,
                                 postParallel, postHaveA, postParallel,
                                 postGainA, postGainB, postPolarity, smoothedWidth,
                                 shelfL, shelfR);
      smoothedDualCabShelfDb = shelfL;
      smoothedDualCabShelfDbR = shelfR;
      appliedDualCabShelfDb = appliedDualCabShelfDbR = 1.0f;
    }
    transitionPhase = TransitionPhase::FadeIn;
    transitionPosition = 0;
    transitionGain = 0.0f;
  } else if (transitionPhase == TransitionPhase::Steady) {
    rackTransitionActive = false;
  }
}

void Plugin::startTransitionFadeOut() {
  if (transitionPhase == TransitionPhase::FadeOut)
    return;
  if (transitionPhase == TransitionPhase::Steady) {
    transitionPhase = TransitionPhase::FadeOut;
    transitionPosition = 0;
    return;
  }
  // Mid-FadeIn: pick the fade-out position whose cosine gain equals the
  // current fade-in gain, so the gain curve stays continuous.
  const float g = std::max(0.0f, std::min(1.0f, transitionGain));
  transitionPhase = TransitionPhase::FadeOut;
  transitionPosition = static_cast<uint32_t>(
      std::acos(g) * 2.0 / kPi * std::max(1.0, sampleRate * 0.005));
}

void Plugin::commitPendingSwitches() {
  for (size_t index = 0; index < kStageCount; ++index) {
    auto& pending = pendingSwitches[index];
    if (!pending.ready) continue;
    LV2FreeModelMsg old{kWorkTypeFree, models[index], irs[index], irsRight[index]};
    models[index] = pending.model;
    irs[index] = pending.ir;
    irsRight[index] = pending.irRight;
    retireRateBundle(activeRateBundles[index]);
    activeRateBundles[index] = pendingRateBundles[index];
    pendingRateBundles[index] = nullptr;
    pending.model = nullptr;
    pending.ir = nullptr;
    pending.irRight = nullptr;
    if (index == stageIndex(Stage::Amp)) ampIsFullRig = pending.fullRig;
    modelPaths[index] = pending.path;
    osApplied[index] = pending.oversampleMode;
    stageNativeRate[index] = models[index] ? pending.nativeRate : 0.0f;
    irTrimApplied[index] = irs[index] ? pending.trimIrSilence : false;
    assert(modelPaths[index].capacity() >= MAX_FILE_NAME + 1);
    notifyPending[index] = true;
    pending.ready = false;
    for (auto& up : osUp[index]) up.reset();
    for (auto& down : osDown[index]) down.reset();
    resetNativeStream(index);
    resetRationalStageStream(index);
    if (index == 2 && cabAlignActive) {
      cabAlign.reset();
      cabAlign.armFadeIn();
    } else if (index == 3 && cab2AlignActive) {
      cab2Align.reset();
      cab2Align.armFadeIn();
    }
    schedule->schedule_work(schedule->handle, sizeof(old), &old);
  }
  osTopologySignature = ~uint64_t{0};
}

void Plugin::reloadModelsForOversample() {
  // Re-send every loaded model path through the worker so the models are
  // re-created with the loader external rate matching the new domain.
  // Never clobber an in-flight load (workResponse re-domains it on completion)
  // or revive an old model path when a pending switch is already queued.
  for (size_t i = 0; i < kStageCount; ++i) {
    const Stage stage = static_cast<Stage>(i);
    const int mode = normalizeLoadMode(stage, desiredStageMode(i));
    const auto& pending = pendingSwitches[i];
    if (pending.ready) {
      const size_t len = strnlen(pending.path, MAX_FILE_NAME);
      if (pending.model && len > 0 && len < MAX_FILE_NAME &&
          normalizeLoadMode(stage, pending.oversampleMode) != mode) {
        scheduleModelLoad(stage, pending.path, len, mode);
      }
    } else if (loadGeneration[i] == respondedGeneration[i] && models[i] &&
               !irs[i] && osApplied[i] != mode && !modelPaths[i].empty() &&
               modelPaths[i].size() < MAX_FILE_NAME) {
      scheduleModelLoad(stage, modelPaths[i].c_str(), modelPaths[i].size(), mode);
    }
  }
}

void Plugin::reloadWavIrsForTrim() {
  const bool autoTrim = desiredAutoTrim();
  for (size_t i : {stageIndex(Stage::Cab), stageIndex(Stage::Cab2)}) {
    const Stage stage = static_cast<Stage>(i);
    const int mode = normalizeLoadMode(stage, desiredStageMode(i));
    const auto& pending = pendingSwitches[i];
    if (pending.ready) {
      const size_t len = strnlen(pending.path, MAX_FILE_NAME);
      if (pending.ir && len > 0 && len < MAX_FILE_NAME &&
          pending.trimIrSilence != autoTrim) {
        scheduleModelLoad(stage, pending.path, len, mode);
      }
    } else if (loadGeneration[i] == respondedGeneration[i] && irs[i] &&
               irTrimApplied[i] != autoTrim && !modelPaths[i].empty() &&
               modelPaths[i].size() < MAX_FILE_NAME &&
               endsWithWav(modelPaths[i].c_str())) {
      scheduleModelLoad(stage, modelPaths[i].c_str(), modelPaths[i].size(), mode);
    }
  }
}

void Plugin::scheduleModelLoad(Stage stage, const char* path, size_t length,
                               int mode) {
  if (!validStage(stage) || !path || length >= MAX_FILE_NAME)
    return;
  const size_t index = stageIndex(stage);
  auto& pending = pendingSwitches[index];
  if (pending.ready) {
    retireRateBundle(pendingRateBundles[index]);
    pendingRateBundles[index] = nullptr;
    LV2FreeModelMsg superseded{kWorkTypeFree, pending.model, pending.ir, pending.irRight};
    schedule->schedule_work(schedule->handle, sizeof(superseded), &superseded);
    pending.model = nullptr;
    pending.ir = nullptr;
    pending.irRight = nullptr;
    pending.ready = false;
  }
  LV2LoadModelMsg message{kWorkTypeLoad, stage,
                          normalizeLoadMode(stage, mode),
                          ++loadGeneration[index], {}, desiredAutoTrim()};
  std::memcpy(message.path, path, length);
  message.path[length] = '\0';
  schedule->schedule_work(schedule->handle, sizeof(message), &message);
}

void Plugin::writePath(Stage stage) {
  const size_t index = stageIndex(stage);
  LV2_Atom_Forge_Frame frame;
  lv2_atom_forge_frame_time(&forge, 0);
  lv2_atom_forge_object(&forge, &frame, 0, uris.patchSet);
  lv2_atom_forge_key(&forge, uris.patchProperty);
  lv2_atom_forge_urid(&forge, uris.stagePath[index]);
  lv2_atom_forge_key(&forge, uris.patchValue);
  lv2_atom_forge_path(&forge,
                      modelPaths[index].c_str(),
                      static_cast<uint32_t>(modelPaths[index].size() + 1));
  lv2_atom_forge_pop(&forge, &frame);
}

void Plugin::writeAllPaths() {
  for (size_t i = 0; i < kStageCount; ++i)
    writePath(static_cast<Stage>(i));
}

uint32_t Plugin::optionsGet(LV2_Handle, LV2_Options_Option*) {
  return LV2_OPTIONS_ERR_UNKNOWN;
}

uint32_t Plugin::optionsSet(LV2_Handle instance, const LV2_Options_Option* options) {
  auto* rig = static_cast<Plugin*>(instance);
  for (int i = 0; options && options[i].key && options[i].type; ++i) {
    if (options[i].key == rig->uris.maxBlockLength && options[i].type == rig->uris.atomInt) {
      rig->setMaxBufferSize(*static_cast<const int32_t*>(options[i].value));
      break;
    }
  }
  return LV2_OPTIONS_SUCCESS;
}

LV2_State_Status Plugin::save(LV2_Handle instance,
                              LV2_State_Store_Function store,
                              LV2_State_Handle handle,
                              uint32_t,
                              const LV2_Feature* const* features) {
  auto* rig = static_cast<Plugin*>(instance);
  auto* mapPath = static_cast<LV2_State_Map_Path*>(lv2_features_data(features, LV2_STATE__mapPath));
  if (!mapPath)
    return LV2_STATE_ERR_NO_FEATURE;
  auto* freePath = static_cast<LV2_State_Free_Path*>(lv2_features_data(features, LV2_STATE__freePath));

  for (size_t i = 0; i < kStageCount; ++i) {
    if ((!rig->models[i] && !rig->irs[i]) || rig->modelPaths[i].empty())
      continue;
    char* abstractPath = mapPath->abstract_path(mapPath->handle, rig->modelPaths[i].c_str());
    store(handle,
          rig->uris.stagePath[i],
          abstractPath,
          std::strlen(abstractPath) + 1,
          rig->uris.atomPath,
          LV2_STATE_IS_POD | LV2_STATE_IS_PORTABLE);
    if (freePath) freePath->free_path(freePath->handle, abstractPath);
#ifndef _WIN32
    else std::free(abstractPath);
#endif
  }
  return LV2_STATE_SUCCESS;
}

LV2_State_Status Plugin::restore(LV2_Handle instance,
                                 LV2_State_Retrieve_Function retrieve,
                                 LV2_State_Handle handle,
                                 uint32_t,
                                 const LV2_Feature* const* features) {
  auto* rig = static_cast<Plugin*>(instance);
  auto* mapPath = static_cast<LV2_State_Map_Path*>(lv2_features_data(features, LV2_STATE__mapPath));
  if (!mapPath)
    return LV2_STATE_ERR_NO_FEATURE;
  auto* freePath = static_cast<LV2_State_Free_Path*>(lv2_features_data(features, LV2_STATE__freePath));

  for (size_t i = 0; i < kStageCount; ++i) {
    size_t size = 0;
    uint32_t type = 0;
    uint32_t flags = 0;
    const void* value = retrieve(handle, rig->uris.stagePath[i], &size, &type, &flags);
    if (!value || type != rig->uris.atomPath)
      continue;
    char* absolutePath = mapPath->absolute_path(mapPath->handle, static_cast<const char*>(value));
    const size_t length = std::strlen(absolutePath);
    if (length < MAX_FILE_NAME) {
      const Stage stage = static_cast<Stage>(i);
      rig->scheduleModelLoad(stage, absolutePath, length,
                             rig->desiredStageMode(i));
    }
    if (freePath) freePath->free_path(freePath->handle, absolutePath);
#ifndef _WIN32
    else std::free(absolutePath);
#endif
  }
  return LV2_STATE_SUCCESS;
}
} // namespace NAMRig
