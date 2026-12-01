#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "amp_engine_mode.h"

namespace NAMRig {

// Zero-lookahead, hysteretic downward expander. Opening and tail tracking use
// separate envelopes so a short release does not swallow the next pick.
class NoiseGate {
 public:
  void configure(double rate, float thresholdDb, float releaseMs) {
    if (active_ && rate == configuredRate_ && thresholdDb == configuredThreshold_ &&
        releaseMs == configuredRelease_) return;
    active_ = thresholdDb > -79.99f;
    if (!active_) {
      onset_ = tail_ = muteReference_ = 0.0f;
      gain_ = 1.0f;
      open_ = true;
      muted_ = false;
      hold_ = qualification_ = onsetGap_ = muteQualification_ = 0;
      return;
    }
    openLevel_ = std::pow(10.0f, thresholdDb * 0.05f);
    closeLevel_ = openLevel_ * 0.501187234f; // 6 dB hysteresis
    const double release = std::max(0.020, releaseMs * 0.001);
    const auto coeff = [rate](double seconds) {
      return static_cast<float>(-std::expm1(-1.0 / (rate * seconds)));
    };
    onsetAttack_ = coeff(0.00015);
    onsetRelease_ = coeff(0.006);
    tailAttack_ = coeff(0.001);
    tailRelease_ = coeff(std::max(0.025, release * 0.5));
    muteReferenceRelease_ = coeff(0.025);
    muteRelease_ = coeff(0.003);
    gainAttack_ = coeff(0.0001);
    gainRelease_ = coeff(release);
    naturalRelease_ = coeff(release * 2.0);
    holdSamples_ = static_cast<uint32_t>(std::ceil(rate * 0.020));
    muteHoldSamples_ = static_cast<uint32_t>(std::ceil(rate * 0.005));
    qualificationSamples_ = static_cast<uint32_t>(std::ceil(rate * 0.00008));
    onsetGapSamples_ = static_cast<uint32_t>(std::ceil(rate * 0.00015));
    muteQualificationSamples_ = static_cast<uint32_t>(std::ceil(rate * 0.003));
    configuredRate_ = rate;
    configuredThreshold_ = thresholdDb;
    configuredRelease_ = releaseMs;
  }

  float process(float input) {
    if (!active_) return input;
    const float level = std::fabs(input);
    onset_ += (level - onset_) * (level > onset_ ? onsetAttack_ : onsetRelease_);
    // Accumulate real above-threshold energy across short AC troughs, but
    // discard evidence between isolated spikes rather than counting aftermath.
    if (level >= openLevel_) {
      onsetGap_ = 0;
      if (qualification_ < qualificationSamples_) ++qualification_;
    } else {
      if (onsetGap_ < onsetGapSamples_) ++onsetGap_;
      if (onsetGap_ >= onsetGapSamples_) qualification_ = 0;
    }
    if (qualification_ >= qualificationSamples_ && onset_ >= closeLevel_) {
      open_ = true;
      muted_ = false;
      muteQualification_ = 0;
      hold_ = holdSamples_;
    }
    // The mute reference is independent of Release: long tail settings must
    // not turn gradual decay into an apparent rapid collapse. Debounce troughs.
    muteReference_ += (level - muteReference_) *
        (level > muteReference_ ? tailAttack_ : muteReferenceRelease_);
    if (!muted_ && onset_ < muteReference_ * 0.25f && onset_ < closeLevel_ * 0.5f) {
      if (muteQualification_ < muteQualificationSamples_) ++muteQualification_;
      if (muteQualification_ >= muteQualificationSamples_) {
        muted_ = true;
        hold_ = std::min(hold_, muteHoldSamples_);
      }
    } else {
      muteQualification_ = 0;
    }
    // An unqualified spike must not lift the closed gate's expansion target.
    const float tailInput = !open_ && level >= openLevel_ ? std::min(level, tail_) : level;
    tail_ += (tailInput - tail_) * (tailInput > tail_ ? tailAttack_
                                  : muted_ ? muteRelease_ : tailRelease_);
    if (open_) {
      if (!muted_ && tail_ >= closeLevel_) {
        hold_ = holdSamples_;
      } else if (hold_ > 0) {
        --hold_;
      } else {
        open_ = false;
      }
    }
    const float relativeTail = tail_ / std::max(closeLevel_, 1.0e-9f);
    const float target = open_ ? 1.0f : std::clamp(relativeTail, 0.001f, 1.0f);
    // Natural tails ease into expansion; deep idle noise and mutes use the
    // requested release. Never extend a deliberate mute's gain release.
    const float tailWeight = muted_ ? 0.0f : std::min(1.0f, relativeTail);
    const float closing = gainRelease_ + (naturalRelease_ - gainRelease_) * tailWeight;
    gain_ += (target - gain_) * (target > gain_ ? gainAttack_ : closing);
    return input * gain_;
  }

 private:
  double configuredRate_ = 0.0;
  float configuredThreshold_ = -80.0f, configuredRelease_ = 0.0f;
  bool active_ = false, open_ = true, muted_ = false;
  float onset_ = 0.0f, tail_ = 0.0f, muteReference_ = 0.0f, gain_ = 1.0f;
  float openLevel_ = 0.0f, closeLevel_ = 0.0f;
  float onsetAttack_ = 0.0f, onsetRelease_ = 0.0f;
  float tailAttack_ = 0.0f, tailRelease_ = 0.0f, muteRelease_ = 0.0f;
  float muteReferenceRelease_ = 0.0f;
  float gainAttack_ = 0.0f, gainRelease_ = 0.0f, naturalRelease_ = 0.0f;
  uint32_t hold_ = 0, qualification_ = 0, onsetGap_ = 0, muteQualification_ = 0;
  uint32_t holdSamples_ = 0, muteHoldSamples_ = 0, qualificationSamples_ = 0;
  uint32_t onsetGapSamples_ = 0, muteQualificationSamples_ = 0;
};

// Static soft-knee compressor curve. Returns positive gain reduction in dB.
inline float compressorReductionDb(float levelDb, float thresholdDb,
                                    float ratio, float kneeDb = 6.0f) {
  ratio = std::max(1.0f, ratio);
  const float slope = 1.0f - 1.0f / ratio;
  const float over = levelDb - thresholdDb;
  if (over <= -0.5f * kneeDb) return 0.0f;
  if (over >= 0.5f * kneeDb) return slope * over;
  const float x = over + 0.5f * kneeDb;
  return slope * x * x / (2.0f * kneeDb);
}

// Detector and gain follower shared by the input and the post-FX compressor.
// When EngineMode::kUpgradeCompressors is enabled:
//   - Decoupled two-stage crest-bridging peak detector (0.6 ms catch / 65 ms
//     crest release -> 10 ms ripple low-pass) converges to exact |x| on steady
//     levels while cutting 55-110 Hz full-wave envelope ripple by >17 dB.
//   - Gain ballistics smooth in the dB domain rather than linear amplitude so
//     Attack/Release curves stay consistent across all gain-reduction depths.
class CompressorCore {
 public:
  void prepare(double rate) noexcept {
    const double safeRate = std::max(1.0, rate);
    if (safeRate == rate_) return;
    rate_ = safeRate;
    envAttack_ = static_cast<float>(-std::expm1(-1.0 / (rate_ * 0.001)));
    envRelease_ = static_cast<float>(-std::expm1(-1.0 / (rate_ * 0.080)));
    fastAttack_ = static_cast<float>(-std::expm1(-1.0 / (rate_ * 0.0006)));
    crestRelease_ = static_cast<float>(-std::expm1(-1.0 / (rate_ * 0.065)));
    rippleLp_ = static_cast<float>(-std::expm1(-1.0 / (rate_ * 0.010)));
    reset();
  }

  void reset() noexcept {
    envelope_ = 0.0f;
    peakEnv_ = 0.0f;
    smoothEnv_ = 0.0f;
    gain_ = 1.0f;
    gainDb_ = 0.0f;
  }

  // Returns the smoothed linear gain for one sample from the detector level.
  float process(float level, float thresholdDb, float ratio, float makeupDb,
                float attackCoeff, float releaseCoeff,
                bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeCompressors)) noexcept {
    if (!enhanced) {
      envelope_ += (level - envelope_) * (level > envelope_ ? envAttack_ : envRelease_);
      if (envelope_ < 1.0e-20f) envelope_ = 0.0f;
      const float db = envelope_ > 1.0e-9f ? 20.0f * std::log10(envelope_) : -180.0f;
      const float reduction = compressorReductionDb(db, thresholdDb, ratio);
      const float targetGain = std::pow(10.0f, (makeupDb - reduction) * 0.05f);
      gain_ += (targetGain - gain_) * (targetGain < gain_ ? attackCoeff : releaseCoeff);
      return gain_;
    }

    peakEnv_ += (level - peakEnv_) * (level > peakEnv_ ? fastAttack_ : crestRelease_);
    if (peakEnv_ < 1.0e-20f) peakEnv_ = 0.0f;
    smoothEnv_ += (peakEnv_ - smoothEnv_) * rippleLp_;
    if (smoothEnv_ < 1.0e-20f) smoothEnv_ = 0.0f;

    const float db = smoothEnv_ > 1.0e-9f ? 20.0f * std::log10(smoothEnv_) : -180.0f;
    const float reduction = compressorReductionDb(db, thresholdDb, ratio);
    const float targetDb = makeupDb - reduction;
    gainDb_ += (targetDb - gainDb_) * (targetDb < gainDb_ ? attackCoeff : releaseCoeff);
    if (std::fabs(targetDb - gainDb_) < 1.0e-6f) gainDb_ = targetDb;
    return std::pow(10.0f, gainDb_ * 0.05f);
  }

 private:
  double rate_ = 0.0;
  float envAttack_ = 0.02f;
  float envRelease_ = 0.00026f;
  float fastAttack_ = 0.034f;
  float crestRelease_ = 0.00032f;
  float rippleLp_ = 0.0021f;
  float envelope_ = 0.0f;
  float peakEnv_ = 0.0f;
  float smoothEnv_ = 0.0f;
  float gain_ = 1.0f;
  float gainDb_ = 0.0f;
};

// Feed-forward, zero-lookahead mono input compressor with click-free 10 ms
// Amount/bypass glide and bit-exact dry passthrough when settled OFF.
class MonoCompressor {
 public:
  void initialize(double rate) noexcept {
    rate_ = std::max(1.0, rate);
    controlCoeff_ = coefficient(10.0f);
    core_.prepare(rate_);
    reset();
  }

  void reset() noexcept {
    amount_ = wet_ = 0.0f;
    core_.reset();
    legacyCore_.reset();
  }

  void process(float* samples, uint32_t count, float amount,
               float attackMs, float releaseMs, bool enabled,
               bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeCompressors)) noexcept {
    const float targetAmount = finiteClamp(amount, 0.0f, 100.0f, 0.0f) * 0.01f;
    if (!enhanced) {
      // Legacy reference: uninitialized 48k detector constants and abrupt bypass reset.
      const float compAmount = enabled ? targetAmount : 0.0f;
      if (compAmount <= 0.0001f) {
        legacyCore_.reset();
        amount_ = wet_ = 0.0f;
        return;
      }
      const float thresholdDb = -12.0f - 24.0f * compAmount;
      const float ratio = 1.0f + 5.0f * compAmount;
      const float makeupDb = 6.0f * compAmount;
      const float attack = coefficient(finiteClamp(attackMs, 0.1f, 100.0f, 8.0f));
      const float release = coefficient(finiteClamp(releaseMs, 1.0f, 1000.0f, 120.0f));
      for (uint32_t i = 0; i < count; ++i) {
        samples[i] *= legacyCore_.process(std::fabs(samples[i]), thresholdDb, ratio,
                                          makeupDb, attack, release, false);
      }
      return;
    }

    const float targetWet = enabled && targetAmount > 0.0f ? 1.0f : 0.0f;
    const float attack = coefficient(finiteClamp(attackMs, 0.1f, 100.0f, 8.0f));
    const float release = coefficient(finiteClamp(releaseMs, 1.0f, 1000.0f, 120.0f));
    for (uint32_t i = 0; i < count; ++i) {
      amount_ = glide(amount_, targetAmount);
      wet_ = glide(wet_, targetWet);
      if (wet_ == 0.0f) {
        core_.reset();
        continue;
      }
      const float gain = core_.process(
          std::fabs(samples[i]), -12.0f - 24.0f * amount_, 1.0f + 5.0f * amount_,
          6.0f * amount_, attack, release, true);
      samples[i] *= 1.0f + wet_ * (gain - 1.0f);
    }
  }

 private:
  static float finiteClamp(float value, float lo, float hi, float fallback) noexcept {
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
  }
  float coefficient(float ms) const noexcept {
    return static_cast<float>(-std::expm1(-1.0 / (rate_ * ms * 0.001)));
  }
  float glide(float current, float target) const noexcept {
    return std::fabs(current - target) < 1.0e-5f ? target
        : current + (target - current) * controlCoeff_;
  }
  double rate_ = 48000.0;
  float controlCoeff_ = 0.002f;
  float amount_ = 0.0f, wet_ = 0.0f;
  CompressorCore core_;
  CompressorCore legacyCore_;
};

// Feed-forward, zero-lookahead stereo compressor. Both channels receive the
// same gain, driven by the louder channel, so compression never shifts the image.
// Amount follows the input compressor's curve; control/bypass changes glide.
class StereoCompressor {
 public:
  void initialize(double rate) {
    rate_ = std::max(1.0, rate);
    controlCoeff_ = coefficient(10.0f);
    core_.prepare(rate_);
    reset();
  }

  void reset() {
    amount_ = wet_ = 0.0f;
    core_.reset();
  }

  void process(float* left, float* right, uint32_t count, float amount,
               float attackMs, float releaseMs, bool enabled,
               bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeCompressors)) {
    const float targetAmount = finiteClamp(amount, 0.0f, 100.0f, 0.0f) * 0.01f;
    const float targetWet = enabled && targetAmount > 0.0f ? 1.0f : 0.0f;
    const float attack = coefficient(finiteClamp(attackMs, 1.0f, 100.0f, 8.0f));
    const float release = coefficient(finiteClamp(releaseMs, 10.0f, 1000.0f, 120.0f));
    for (uint32_t i = 0; i < count; ++i) {
      amount_ = glide(amount_, targetAmount);
      wet_ = glide(wet_, targetWet);
      if (wet_ == 0.0f) {
        core_.reset();
        continue; // Settled OFF / Amount 0 is bit-exact, including stereo IRs.
      }
      const float level = std::max(std::fabs(left[i]), std::fabs(right[i]));
      const float gain = core_.process(
          level, -12.0f - 24.0f * amount_, 1.0f + 5.0f * amount_,
          6.0f * amount_, attack, release, enhanced);
      const float linkedGain = 1.0f + wet_ * (gain - 1.0f);
      left[i] *= linkedGain;
      right[i] *= linkedGain;
    }
  }

 private:
  static float finiteClamp(float value, float lo, float hi, float fallback) {
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
  }
  float coefficient(float ms) const {
    return static_cast<float>(-std::expm1(-1.0 / (rate_ * ms * 0.001)));
  }
  float glide(float current, float target) const {
    return std::fabs(current - target) < 1.0e-5f ? target
        : current + (target - current) * controlCoeff_;
  }
  double rate_ = 48000.0;
  float controlCoeff_ = 0.002f;
  float amount_ = 0.0f, wet_ = 0.0f;
  CompressorCore core_;
};

} // namespace NAMRig
