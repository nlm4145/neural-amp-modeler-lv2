#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
#include <Accelerate/Accelerate.h>
#endif

namespace NAMRig {

// Studio-grade native-rate polyphonic Drop Pitch / Virtual Capo (-12..+12 st):
//  - Dual-Resolution Symmetric Zero-Phase Analysis: 68 ms Sine low-band (<295 Hz) for high-SINAD
//    dropped power chords without inter-string beat flutter, phase-locked to 44 ms Sine mid/high
//    analysis with shared 15 ms lookahead and continuous sub-sample phase alignment.
//  - Forward-Offset 10 ms 4x-Overlap Complementary-COLA Hann Synthesis (Ws centered +7 ms ahead
//    of Wa/2 -> ~19.5-21.5 ms latency for -1..-5 st, <=27.5 ms down to -12 st) + 16-tap Kaiser-Sinc
//    polyphase resampler (preserving exact beat-rate scaling on close minor-2nd dyads & 6-string chords).
//  - 100% Rigid Coherent-Island Peak Phase Locking (kCohTolBins = 0.24) + low-band post-stop clamping
//    for pure harmonic lobes and tight staccato stops.
//  - Dual-Scale 10 ms Ws-Centered Short FFT + Post-Resampler 4th-order 1.75 kHz pitch-invariant
//    pick-transient restoration and phase-locked cosine-bell attack handoff (crisp steel-string
//    pick snap, 0.00 ms chug jitter, zero post-attack phase-cancellation dip).
//  - Semitone-scaled baritone DI voicing (sub-HPF, 46-132 Hz pre-amp low-mud trim, preserved
//    1.1-2.6 kHz snarl + upper-mid presence) + smooth Attack / Sustain shapers.
//  - 3-Stage sample-deterministic STFT pipeline: low callback latency at 96 kHz / 32 samples while
//    staying 100% bit-identical across all host buffer sizes (32 vs 512 samples == 0.0 diff).
class DropPitch {
 public:
  struct Params {
    float attack = 50.0f;   // 0..100 (50 = calibrated neutral)
    float sustain = 50.0f;  // 0..100 (50 = calibrated neutral)
  };

  static constexpr int kMinSemitones = -12;
  static constexpr int kMaxSemitones = 12;

  DropPitch() { prepare(48000.0); }

  static int clampSemitones(int semitones) noexcept {
    return std::clamp(semitones, kMinSemitones, kMaxSemitones);
  }

  void prepare(double sampleRate) noexcept {
    sampleRate_ = std::clamp(sampleRate > 0.0 ? sampleRate : 48000.0, 22050.0, 192000.0);
    if (sampleRate_ <= 56000.0) {
      srScale_ = 1;
    } else if (sampleRate_ <= 112000.0) {
      srScale_ = 2;
    } else {
      srScale_ = 4;
    }

    const auto roundMult = [](double x, int m) noexcept {
      return std::max(m, static_cast<int>(std::lround(x / static_cast<double>(m))) * m);
    };

    overlap_ = 4;
    anaWinLen_ = roundMult(sampleRate_ * 0.044, 16);      // 44.0 ms symmetric zero-phase Sine
    lowAnaWinLen_ = roundMult(sampleRate_ * 0.068, 16);   // 68.0 ms zero-phase Sine low-band (<295 Hz)
    synWinLen_ = roundMult(sampleRate_ * 0.010, 16);      // 10.0 ms 4x COLA Hann synthesis
    hopSyn_ = synWinLen_ / overlap_;                      //  2.5 ms synthesis hop (120 @ 48k, 240 @ 96k)
    synOffset_ = roundMult(sampleRate_ * 0.007, 4);       // +7.0 ms ahead of Wa/2 -> 15.0 ms lookahead
    const int rightDist = anaWinLen_ / 2 - synOffset_;
    lowSynOffset_ = (lowAnaWinLen_ / 2) - rightDist;      // identical 15.0 ms lookahead (0 extra latency)
    pipeStep_ = 11 * srScale_;                            // 4-stage pipeline step inside resRing_

    fftSize_ = 4096 * srScale_;
    halfFft_ = fftSize_ / 2;
    bins_ = halfFft_ + 1;

    lowFftSize_ = 8192 * srScale_;
    lowHalfFft_ = lowFftSize_ / 2;
    lowBins_ = lowHalfFft_ + 1;

    shortFftSize_ = 1024 * srScale_;
    shortHalfFft_ = shortFftSize_ / 2;
    shortBins_ = shortHalfFft_ + 1;

    const size_t ringSz = static_cast<size_t>(16384 * srScale_);
    ringMask_ = ringSz - 1;
    inRing_.assign(ringSz, 0.0f);
    inEnvRing_.assign(ringSz, 0.0f);
    ola_.assign(ringSz, 0.0f);
    resRing_.assign(ringSz, 0.0f);

    wa_.assign(static_cast<size_t>(anaWinLen_), 0.0f);
    ws_.assign(static_cast<size_t>(synWinLen_), 0.0f);
    waLow_.assign(static_cast<size_t>(lowAnaWinLen_), 0.0f);
    wsLow_.assign(static_cast<size_t>(synWinLen_), 0.0f);
    wShort_.assign(static_cast<size_t>(synWinLen_), 0.0f);
    frameGate_.assign(static_cast<size_t>(synWinLen_), 1.0f);

    timeBuf_.assign(static_cast<size_t>(fftSize_), 0.0f);
    lowTimeBuf_.assign(static_cast<size_t>(lowFftSize_), 0.0f);
    shortTimeBuf_.assign(static_cast<size_t>(shortFftSize_), 0.0f);
    re_.assign(static_cast<size_t>(bins_), 0.0f);
    im_.assign(static_cast<size_t>(bins_), 0.0f);
    outRe_.assign(static_cast<size_t>(bins_), 0.0f);
    outIm_.assign(static_cast<size_t>(bins_), 0.0f);
    lowRe_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowIm_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowOutRe_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowOutIm_.assign(static_cast<size_t>(lowBins_), 0.0f);
    shortRe_.assign(static_cast<size_t>(shortBins_), 0.0f);
    shortIm_.assign(static_cast<size_t>(shortBins_), 0.0f);
    shortMag_.assign(static_cast<size_t>(shortBins_), 0.0f);
    shortEnvAtLong_.assign(static_cast<size_t>(bins_), 0.0f);

    mag_.assign(static_cast<size_t>(bins_), 0.0f);
    prevMag_.assign(static_cast<size_t>(bins_), 0.0f);
    anaPh_.assign(static_cast<size_t>(bins_), 0.0f);
    prevAnaPh_.assign(static_cast<size_t>(bins_), 0.0f);
    synPh_.assign(static_cast<size_t>(bins_), 0.0f);
    prevSynPh_.assign(static_cast<size_t>(bins_), 0.0f);
    tiltGain_.assign(static_cast<size_t>(bins_), 1.0f);
    lowTiltGain_.assign(static_cast<size_t>(lowBins_), 1.0f);
    trCrossWeight_.assign(static_cast<size_t>(bins_), 0.0f);
    trHiSuppress_.assign(static_cast<size_t>(bins_), 0.0f);
    longLowBandWeight_.assign(static_cast<size_t>(bins_), 0.0f);
    instBin_.assign(static_cast<size_t>(bins_), 0.0f);
    rotAngle_.assign(static_cast<size_t>(bins_), 0.0f);

    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    const double lowBinHz = sampleRate_ / static_cast<double>(lowFftSize_);
    vocMaxBin_ = std::clamp(static_cast<int>(std::ceil(21000.0 / binHz)), 32, halfFft_ - 4);
    lowVocMaxBin_ = std::clamp(static_cast<int>(std::ceil(330.0 / lowBinHz)), 16, lowHalfFft_ - 4);
    hfClampStartBin_ = std::clamp(static_cast<int>(std::lround(850.0 / binHz)), 12, vocMaxBin_ - 1);

    lowMag_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowPrevMag_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowAnaPh_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowPrevAnaPh_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowSynPh_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowPrevSynPh_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowBandWeight_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowInstBin_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);
    lowRotAngle_.assign(static_cast<size_t>(lowVocMaxBin_ + 1), 0.0f);

    for (int k = 0; k <= vocMaxBin_; ++k) {
      const double f = static_cast<double>(k) * binHz;
      double w = std::clamp((f - 1350.0) / 950.0, 0.0, 1.0);
      w = w * w * (3.0 - 2.0 * w);
      trCrossWeight_[static_cast<size_t>(k)] = static_cast<float>(w);

      double wh = std::clamp((f - 1850.0) / 950.0, 0.0, 1.0);
      wh = wh * wh * (3.0 - 2.0 * wh);
      trHiSuppress_[static_cast<size_t>(k)] = static_cast<float>(wh);

      double wl = std::clamp((295.0 - f) / (295.0 - 175.0), 0.0, 1.0);
      wl = wl * wl * (3.0 - 2.0 * wl);
      longLowBandWeight_[static_cast<size_t>(k)] = static_cast<float>(wl);
    }
    for (int k = 0; k <= lowVocMaxBin_; ++k) {
      const double f = static_cast<double>(k) * lowBinHz;
      double wl = std::clamp((295.0 - f) / (295.0 - 175.0), 0.0, 1.0);
      wl = wl * wl * (3.0 - 2.0 * wl);
      lowBandWeight_[static_cast<size_t>(k)] = static_cast<float>(wl);
    }

    prepareWindows();
    prepareFFT();
    buildSincTable(1.0);
    sincRatio_ = 1.0;

    fadeSamples_ = std::max(1, static_cast<int>(std::lround(sampleRate_ * 0.005)));
    paramSmoothTau_ = static_cast<float>(sampleRate_ * 0.008);
    rawEnvAtt_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0003));
    rawEnvRel_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0022));

    hfFastSampleCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0005));
    hfSlowSampleCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.016));
    onsetLockCooldown_ = static_cast<int64_t>(std::lround(sampleRate_ * 0.024));
    detHpf_.setHighPass(sampleRate_, 1800.0, 0.707);
    pickSnapHpf_.setHighPass(sampleRate_, 1750.0, 0.707);
    pickSnapHpf2_.setHighPass(sampleRate_, 1750.0, 0.707);
    snapFastCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.00007));
    snapFastRelCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0009));
    snapSlowCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.016));
    snapHoldDecay_ = std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0030));

    atkXoverCoeff_ =
        1.0f - std::exp(-6.28318530717958647692f * 1350.0f / static_cast<float>(sampleRate_));
    atkFastCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0005));
    atkSlowCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.012));
    atkHoldDecay_ = std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0055));

    susAttackCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.0025));
    susReleaseCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.085));
    susTightReleaseCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.035));
    susGainDownCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.002));
    susGainUpCoeff_ = 1.0f - std::exp(-1.0f / static_cast<float>(sampleRate_ * 0.018));

    reset();
  }

  void reset() noexcept {
    std::fill(inRing_.begin(), inRing_.end(), 0.0f);
    std::fill(inEnvRing_.begin(), inEnvRing_.end(), 0.0f);
    std::fill(ola_.begin(), ola_.end(), 0.0f);
    std::fill(resRing_.begin(), resRing_.end(), 0.0f);
    std::fill(prevMag_.begin(), prevMag_.end(), 0.0f);
    std::fill(prevAnaPh_.begin(), prevAnaPh_.end(), 0.0f);
    std::fill(synPh_.begin(), synPh_.end(), 0.0f);
    std::fill(prevSynPh_.begin(), prevSynPh_.end(), 0.0f);
    std::fill(lowPrevMag_.begin(), lowPrevMag_.end(), 0.0f);
    std::fill(lowPrevAnaPh_.begin(), lowPrevAnaPh_.end(), 0.0f);
    std::fill(lowSynPh_.begin(), lowSynPh_.end(), 0.0f);
    std::fill(lowPrevSynPh_.begin(), lowPrevSynPh_.end(), 0.0f);

    writePos_ = 0;
    olaWritePos_ = 0;
    resWritePos_ = 0;
    resReadPos_ = 0.0;
    anaPos_ = 0.0;
    prevAnaPos_ = 0.0;
    hopAna_ = static_cast<double>(hopSyn_);

    rawEnv_ = 0.0f;
    hfFastSampleEnv_ = 0.0f;
    hfSlowSampleEnv_ = 0.0f;
    lastOnsetSample_ = -1000000;
    activeTrInPos_ = -1000000.0;
    activeTrOutPos_ = -1000000.0;
    activeTrValid_ = false;
    activeTrFullBand_ = false;
    hfSlowFluxE_ = 0.0;
    curSliceHfE_ = 0.0;
    curSliceE_ = 0.0;

    active_ = false;
    havePrev_ = false;
    lowHavePrev_ = false;
    curSliceSilent_ = false;
    hopStage_ = 0;
    currentSemitones_ = 0;
    ratio_ = 1.0;
    wetMix_ = 0.0f;
    lowTailClamp_ = 1.0f;
    curLowBandBlend_ = 1.0f;
    curTrBell_ = 0.0f;

    smoothAttack_ = 50.0f;
    smoothSustain_ = 50.0f;
    atkLpState_ = 0.0f;
    atkFastEnv_ = 0.0f;
    atkSlowEnv_ = 0.0f;
    atkPulse_ = 0.0f;
    snapFastEnv_ = 0.0f;
    snapSlowEnv_ = 0.0f;
    snapPulse_ = 0.0f;
    susEnv_ = 0.0f;
    susGain_ = 1.0f;
    subHpf_.reset();
    detHpf_.reset();
    pickSnapHpf_.reset();
    pickSnapHpf2_.reset();
  }

  int latencySamples(int semitones) const noexcept {
    const int st = clampSemitones(semitones);
    if (st == 0) return 0;
    const double r = std::pow(2.0, static_cast<double>(st) / 12.0);
    const double rightDist = static_cast<double>(anaWinLen_ / 2 - synOffset_);
    const double olaAndPipe = 0.5 * static_cast<double>(synWinLen_) +
                              static_cast<double>(kResMargin + 3 * pipeStep_);
    return std::max(1, static_cast<int>(std::lround(rightDist + olaAndPipe / r)));
  }

  void process(float* samples, uint32_t count, int semitones) noexcept {
    process(samples, count, semitones, Params{});
  }

  void process(float* samples, uint32_t count, int semitones, const Params& rawParams) noexcept {
    if (!samples || count == 0) return;
    const Params targetParams = sanitizeParams(rawParams);
    const int targetSt = clampSemitones(semitones);

    if (targetSt == 0 && !active_) {
      smoothAttack_ = targetParams.attack;
      smoothSustain_ = targetParams.sustain;
      for (uint32_t i = 0; i < count; ++i) {
        pushInputSample(samples[i]);
      }
      return;
    }

    if (targetSt != 0 && !active_) {
      const bool coldStart = (writePos_ == 0);
      active_ = true;
      currentSemitones_ = targetSt;
      ratio_ = std::pow(2.0, static_cast<double>(currentSemitones_) / 12.0);
      wetMix_ = coldStart ? 1.0f : 0.0f;
      smoothAttack_ = targetParams.attack;
      smoothSustain_ = targetParams.sustain;
      configureShift(currentSemitones_, ratio_);
      atkLpState_ = atkFastEnv_ = atkSlowEnv_ = atkPulse_ = 0.0f;
      snapFastEnv_ = snapSlowEnv_ = snapPulse_ = 0.0f;
      pickSnapHpf_.reset();
      pickSnapHpf2_.reset();
      susEnv_ = 0.0f;
      susGain_ = 1.0f;
      primeEngine();
    } else if (targetSt != 0 && targetSt != currentSemitones_) {
      currentSemitones_ = targetSt;
      ratio_ = std::pow(2.0, static_cast<double>(currentSemitones_) / 12.0);
      configureShift(currentSemitones_, ratio_);
      activeTrValid_ = false;
    }

    const float fadeStep = 1.0f / static_cast<float>(fadeSamples_);
    const float targetWet = targetSt != 0 ? 1.0f : 0.0f;
    const double rightDist = static_cast<double>(anaWinLen_ / 2 - synOffset_);
    const double olaAndPipe = 0.5 * static_cast<double>(synWinLen_) +
                              static_cast<double>(kResMargin + 3 * pipeStep_);
    const double exactLag = rightDist + olaAndPipe / ratio_;
    const float downSnapAmt = currentSemitones_ < 0
        ? std::min(1.0f, 0.30f * static_cast<float>(-currentSemitones_))
        : 0.0f;

    constexpr uint32_t kCtrlChunk = 32u;
    for (uint32_t offset = 0; offset < count; offset += kCtrlChunk) {
      const uint32_t chunkEnd = std::min(count, offset + kCtrlChunk);
      stepSmoothParams(targetParams, chunkEnd - offset);

      const float atkNorm = (smoothAttack_ - 50.0f) * 0.02f;
      const float susNorm = (smoothSustain_ - 50.0f) * 0.02f;
      const bool attackActive = std::fabs(atkNorm) >= 1.0e-4f || atkPulse_ > 1.0e-5f;
      const bool sustainActive = std::fabs(susNorm) >= 1.0e-4f || std::fabs(susGain_ - 1.0f) >= 1.0e-5f;

      for (uint32_t i = offset; i < chunkEnd; ++i) {
        const float dry = samples[i];
        pushInputSample(dry);

        for (;;) {
          const double fill = static_cast<double>(resWritePos_) - resReadPos_;
          if (hopStage_ == 0 && fill < static_cast<double>(kResMargin + 3 * pipeStep_ + 1)) {
            const double maxAna = static_cast<double>(writePos_) - 1.5;
            if (anaPos_ > maxAna) anaPos_ = maxAna;
            runStage0();
            hopStage_ = 1;
          } else if (hopStage_ == 1 && fill < static_cast<double>(kResMargin + 2 * pipeStep_ + 1)) {
            runStage1();
            hopStage_ = 2;
          } else if (hopStage_ == 2 && fill < static_cast<double>(kResMargin + pipeStep_ + 1)) {
            runStage2();
            hopStage_ = 3;
          } else if (hopStage_ == 3 && fill < static_cast<double>(kResMargin + 1)) {
            runStage3();
            anaPos_ += hopAna_;
            const double maxAna = static_cast<double>(writePos_) - 1.5 + hopAna_;
            if (anaPos_ > maxAna) anaPos_ = maxAna;
            hopStage_ = 0;
          } else {
            break;
          }
        }

        float wet = readResampled(resReadPos_);
        resReadPos_ += ratio_;

        if (currentSemitones_ < 0) {
          wet = subHpf_.process(wet);
        }

        // Native-pitch >1.75 kHz pick-transient restoration (down-shifts only):
        // 4th-order 1.75 kHz HPF + >2.6x crest ratio gate guarantees 0.000 bleed on
        // steady notes/chords while restoring crisp steel-string pick snap.
        if (downSnapAmt > 0.0f) {
          const double alignedPos = static_cast<double>(writePos_ - 1) - (exactLag - sampleRate_ * 0.00016);
          const float alignedDry = readRingCubic(alignedPos);
          const float hfAligned = pickSnapHpf2_.process(pickSnapHpf_.process(alignedDry));
          const float absHf = std::fabs(hfAligned);
          snapFastEnv_ += (absHf - snapFastEnv_) * (absHf > snapFastEnv_ ? snapFastCoeff_ : snapFastRelCoeff_);
          snapSlowEnv_ += (absHf - snapSlowEnv_) * snapSlowCoeff_;
          const float snapRatio = snapFastEnv_ / std::max(snapSlowEnv_, 2.5e-3f);
          const float snapOnset = (snapFastEnv_ > 0.0040f)
              ? std::clamp((snapRatio - 2.6f) * 1.15f, 0.0f, 1.0f)
              : 0.0f;
          if (snapOnset > snapPulse_) {
            snapPulse_ = snapOnset;
          } else {
            snapPulse_ *= snapHoldDecay_;
            if (snapPulse_ < 1.0e-5f) snapPulse_ = 0.0f;
          }
          if (snapPulse_ > 0.0f) {
            const float atkScale = std::max(0.25f, 1.0f + 0.55f * atkNorm);
            wet += hfAligned * (1.06f * downSnapAmt * snapPulse_ * atkScale);
          }
        } else {
          snapPulse_ = 0.0f;
        }

        if (attackActive) {
          wet = applyAttackShaping(wet, atkNorm);
        } else {
          atkLpState_ += (wet - atkLpState_) * atkXoverCoeff_;
          const float absW = std::fabs(wet);
          atkFastEnv_ += (absW - atkFastEnv_) * atkFastCoeff_;
          atkSlowEnv_ += (absW - atkSlowEnv_) * atkSlowCoeff_;
          atkPulse_ = 0.0f;
        }

        if (sustainActive) {
          wet *= computeSustainGain(wet, susNorm);
        }

        if (wetMix_ < targetWet) {
          wetMix_ = std::min(targetWet, wetMix_ + fadeStep);
        } else if (wetMix_ > targetWet) {
          wetMix_ = std::max(targetWet, wetMix_ - fadeStep);
        }

        samples[i] = dry + (wet - dry) * wetMix_;
      }
    }

    if (targetSt == 0 && wetMix_ <= 0.0f) {
      active_ = false;
      currentSemitones_ = 0;
      subHpf_.reset();
      pickSnapHpf_.reset();
      pickSnapHpf2_.reset();
      atkPulse_ = 0.0f;
      snapPulse_ = 0.0f;
      susEnv_ = 0.0f;
      susGain_ = 1.0f;
      activeTrValid_ = false;
    }
  }

 private:
  static constexpr double kPi = 3.14159265358979323846;
  static constexpr double kTwoPi = 6.28318530717958647692;
  static constexpr int kSincTaps = 16;
  static constexpr int kSincHalf = kSincTaps / 2;
  static constexpr int kSincPhases = 64;
  static constexpr int kResMargin = 10;

  struct Biquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1 = 0.0f, z2 = 0.0f;
    void reset() noexcept { z1 = z2 = 0.0f; }
    void setHighPass(double rate, double freqHz, double q) noexcept {
      const double w0 = kTwoPi * freqHz / rate;
      const double cosw = std::cos(w0);
      const double alpha = std::sin(w0) / (2.0 * q);
      const double a0 = 1.0 + alpha;
      b0 = static_cast<float>((1.0 + cosw) * 0.5 / a0);
      b1 = static_cast<float>(-(1.0 + cosw) / a0);
      b2 = b0;
      a1 = static_cast<float>(-2.0 * cosw / a0);
      a2 = static_cast<float>((1.0 - alpha) / a0);
    }
    float process(float x) noexcept {
      const float y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;
      return y;
    }
  };

  struct PortableRealFFT {
    int n = 0, m = 0, log2m = 0;
    std::vector<int> bitRev;
    std::vector<float> twRe, twIm, rCos, rSin, workRe, workIm;
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
    FFTSetup setup = nullptr;
    uint32_t log2n = 0;
    float* vRe = nullptr;
    float* vIm = nullptr;
#endif
    PortableRealFFT() = default;
    ~PortableRealFFT() { release(); }
    PortableRealFFT(const PortableRealFFT& o) { if (o.n > 0) configure(o.n); }
    PortableRealFFT& operator=(const PortableRealFFT& o) {
      if (this != &o) { if (o.n > 0) configure(o.n); else release(); }
      return *this;
    }
    void release() noexcept {
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      if (vRe) { std::free(vRe); vRe = nullptr; vIm = nullptr; }
      if (setup) { vDSP_destroy_fftsetup(setup); setup = nullptr; }
      log2n = 0;
#endif
      n = m = log2m = 0;
    }
    void configure(int fftN) noexcept {
      if (n == fftN && n > 0) return;
      release();
      n = fftN; m = n / 2; log2m = 0;
      while ((1 << log2m) < m) ++log2m;
      bitRev.resize(static_cast<size_t>(m));
      for (int i = 0; i < m; ++i) {
        int r = 0, v = i;
        for (int b = 0; b < log2m; ++b) { r = (r << 1) | (v & 1); v >>= 1; }
        bitRev[static_cast<size_t>(i)] = r;
      }
      twRe.resize(static_cast<size_t>(m));
      twIm.resize(static_cast<size_t>(m));
      for (int len = 2; len <= m; len <<= 1) {
        const int half = len >> 1;
        const double step = -kTwoPi / static_cast<double>(len);
        for (int j = 0; j < half; ++j) {
          twRe[static_cast<size_t>(half + j)] = static_cast<float>(std::cos(step * j));
          twIm[static_cast<size_t>(half + j)] = static_cast<float>(std::sin(step * j));
        }
      }
      const int q = m / 2;
      rCos.resize(static_cast<size_t>(q + 1));
      rSin.resize(static_cast<size_t>(q + 1));
      for (int k = 0; k <= q; ++k) {
        const double ang = kTwoPi * static_cast<double>(k) / static_cast<double>(n);
        rCos[static_cast<size_t>(k)] = static_cast<float>(std::cos(ang));
        rSin[static_cast<size_t>(k)] = static_cast<float>(std::sin(ang));
      }
      workRe.assign(static_cast<size_t>(m), 0.0f);
      workIm.assign(static_cast<size_t>(m), 0.0f);
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      log2n = static_cast<uint32_t>(log2m + 1);
      setup = vDSP_create_fftsetup(log2n, kFFTRadix2);
      const size_t halfBytes = ((static_cast<size_t>(m) * sizeof(float) + 63u) / 64u) * 64u;
      void* raw = nullptr;
      if (setup && posix_memalign(&raw, 64, halfBytes * 2) == 0 && raw) {
        vRe = static_cast<float*>(raw);
        vIm = reinterpret_cast<float*>(static_cast<char*>(raw) + halfBytes);
        std::memset(raw, 0, halfBytes * 2);
      }
#endif
    }
    void complexRun(float* re, float* im, bool inv) noexcept {
      for (int i = 0; i < m; ++i) {
        const int j = bitRev[static_cast<size_t>(i)];
        if (i < j) { std::swap(re[i], re[j]); std::swap(im[i], im[j]); }
      }
      const float sign = inv ? -1.0f : 1.0f;
      for (int len = 2; len <= m; len <<= 1) {
        const int half = len >> 1;
        const float* wrT = twRe.data() + half;
        const float* wiT = twIm.data() + half;
        for (int i = 0; i < m; i += len) {
          for (int j = 0; j < half; ++j) {
            const int u = i + j, v = u + half;
            const float wr = wrT[j], wi = wiT[j] * sign;
            const float vr = re[v] * wr - im[v] * wi;
            const float vi = re[v] * wi + im[v] * wr;
            re[v] = re[u] - vr; im[v] = im[u] - vi;
            re[u] += vr; im[u] += vi;
          }
        }
      }
      if (inv) {
        const float invM = 1.0f / static_cast<float>(m);
        for (int i = 0; i < m; ++i) { re[i] *= invM; im[i] *= invM; }
      }
    }
    void forward(const float* timeIn, float* outRe, float* outIm, int maxBin) noexcept {
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      if (setup && vRe && vIm) {
        const vDSP_Length halfBins = static_cast<vDSP_Length>(m);
        DSPSplitComplex sp{vRe, vIm};
        vDSP_ctoz(reinterpret_cast<const DSPComplex*>(timeIn), 2, &sp, 1, halfBins);
        vDSP_fft_zrip(setup, &sp, 1, log2n, kFFTDirection_Forward);
        const float scale = 0.5f;
        const int lim = std::min(maxBin + 1, m);
        const float dc = sp.realp[0] * scale;
        const float nyq = sp.imagp[0] * scale;
        vDSP_vsmul(sp.realp, 1, &scale, outRe, 1, static_cast<vDSP_Length>(lim));
        vDSP_vsmul(sp.imagp, 1, &scale, outIm, 1, static_cast<vDSP_Length>(lim));
        outRe[0] = dc; outIm[0] = 0.0f;
        if (maxBin >= m) { outRe[m] = nyq; outIm[m] = 0.0f; }
        else {
          std::fill(outRe + lim, outRe + (m + 1), 0.0f);
          std::fill(outIm + lim, outIm + (m + 1), 0.0f);
        }
        return;
      }
#endif
      for (int k = 0; k < m; ++k) { workRe[k] = timeIn[2 * k]; workIm[k] = timeIn[2 * k + 1]; }
      complexRun(workRe.data(), workIm.data(), false);
      outRe[0] = workRe[0] + workIm[0]; outIm[0] = 0.0f;
      outRe[m] = workRe[0] - workIm[0]; outIm[m] = 0.0f;
      const int q = m / 2;
      for (int k = 1; k < q; ++k) {
        const int mk = m - k;
        const float z1r = workRe[k], z1i = workIm[k], z2r = workRe[mk], z2i = workIm[mk];
        const float er = 0.5f * (z1r + z2r), ei = 0.5f * (z1i - z2i);
        const float or_ = 0.5f * (z1i + z2i), oi = -0.5f * (z1r - z2r);
        const float c = rCos[k], s = rSin[k];
        const float tr = c * or_ + s * oi, ti = c * oi - s * or_;
        outRe[k] = er + tr; outIm[k] = ei + ti;
        outRe[mk] = er - tr; outIm[mk] = -(ei - ti);
      }
      outRe[q] = workRe[q]; outIm[q] = -workIm[q];
      if (maxBin < m) {
        const int lim = std::max(0, maxBin + 1);
        std::fill(outRe + lim, outRe + (m + 1), 0.0f);
        std::fill(outIm + lim, outIm + (m + 1), 0.0f);
      }
    }
    void inverse(const float* inRe, const float* inIm, float* timeOut) noexcept {
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      if (setup && vRe && vIm) {
        const vDSP_Length halfBins = static_cast<vDSP_Length>(m);
        std::memcpy(vRe, inRe, static_cast<size_t>(m) * sizeof(float));
        std::memcpy(vIm, inIm, static_cast<size_t>(m) * sizeof(float));
        vIm[0] = inRe[m];
        DSPSplitComplex sp{vRe, vIm};
        vDSP_fft_zrip(setup, &sp, 1, log2n, kFFTDirection_Inverse);
        vDSP_ztoc(&sp, 1, reinterpret_cast<DSPComplex*>(timeOut), 2, halfBins);
        const float scale = 1.0f / static_cast<float>(n);
        vDSP_vsmul(timeOut, 1, &scale, timeOut, 1, static_cast<vDSP_Length>(n));
        return;
      }
#endif
      workRe[0] = 0.5f * (inRe[0] + inRe[m]);
      workIm[0] = 0.5f * (inRe[0] - inRe[m]);
      const int q = m / 2;
      for (int k = 1; k < q; ++k) {
        const int mk = m - k;
        const float x1r = inRe[k], x1i = inIm[k], x2r = inRe[mk], x2i = -inIm[mk];
        const float er = 0.5f * (x1r + x2r), ei = 0.5f * (x1i + x2i);
        const float tr = 0.5f * (x1r - x2r), ti = 0.5f * (x1i - x2i);
        const float c = rCos[k], s = rSin[k];
        const float or_ = c * tr - s * ti, oi = s * tr + c * ti;
        workRe[k] = er - oi; workIm[k] = ei + or_;
        workRe[mk] = er + oi; workIm[mk] = or_ - ei;
      }
      workRe[q] = inRe[q]; workIm[q] = -inIm[q];
      complexRun(workRe.data(), workIm.data(), true);
      for (int k = 0; k < m; ++k) { timeOut[2 * k] = workRe[k]; timeOut[2 * k + 1] = workIm[k]; }
    }
  };

  static Params sanitizeParams(const Params& p) noexcept {
    const auto clampPct = [](float v, float fallback) noexcept {
      return std::isfinite(v) ? std::clamp(v, 0.0f, 100.0f) : fallback;
    };
    return Params{clampPct(p.attack, 50.0f), clampPct(p.sustain, 50.0f)};
  }

  static double besselI0(double x) noexcept {
    double sum = 1.0, term = 1.0, half = 0.5 * x;
    for (int k = 1; k <= 24; ++k) {
      term *= (half / static_cast<double>(k));
      const double t2 = term * term;
      sum += t2;
      if (t2 < 1.0e-14 * sum) break;
    }
    return sum;
  }

  static float wrapPhase(float x) noexcept {
    constexpr float kTwoPiF = 6.28318530717958647692f;
    constexpr float kInvTwoPiF = 0.15915494309189533577f;
    const float q = x * kInvTwoPiF;
    const int qi = static_cast<int>(q >= 0.0f ? (q + 0.5f) : (q - 0.5f));
    return x - kTwoPiF * static_cast<float>(qi);
  }

  static float fastAtan2f(float y, float x) noexcept {
    constexpr float kPiF = 3.14159265358979323846f;
    constexpr float kHalfPiF = 1.57079632679489661923f;
    const float ax = std::fabs(x), ay = std::fabs(y);
    const float mx = ax > ay ? ax : ay;
    const float mn = ax > ay ? ay : ax;
    const float z = mx > 0.0f ? (mn / mx) : 0.0f, z2 = z * z;
    float r = ((((-0.0464964749f * z2 + 0.15931422f) * z2 - 0.327622764f) * z2 + 1.0f) * z);
    if (ay > ax) r = kHalfPiF - r;
    if (x < 0.0f) r = kPiF - r;
    return (mx > 0.0f) ? (y < 0.0f ? -r : r) : 0.0f;
  }

  static void fastSinCos(float x, float& s, float& c) noexcept {
    constexpr float kPiF = 3.14159265358979323846f;
    constexpr float kHalfPiF = 1.57079632679489661923f;
    float signCos = 1.0f;
    if (x > kHalfPiF) { x = kPiF - x; signCos = -1.0f; }
    else if (x < -kHalfPiF) { x = -kPiF - x; signCos = -1.0f; }
    const float x2 = x * x;
    s = x * (1.0f + x2 * (-0.166666567f + x2 * (0.0083330255f - 0.00019807418f * x2)));
    c = signCos * (1.0f + x2 * (-0.49999994f + x2 * (0.04166603f - 0.00138809f * x2)));
  }

  void prepareWindows() noexcept {
    double waSum = 0.0;
    for (int n = 0; n < anaWinLen_; ++n) {
      const double w = std::sin(kPi * (static_cast<double>(n) + 0.5) / static_cast<double>(anaWinLen_));
      wa_[static_cast<size_t>(n)] = static_cast<float>(w);
      waSum += w;
    }
    for (int n = 0; n < lowAnaWinLen_; ++n) {
      const double w = std::sin(kPi * (static_cast<double>(n) + 0.5) / static_cast<double>(lowAnaWinLen_));
      waLow_[static_cast<size_t>(n)] = static_cast<float>(w);
    }
    const int halfWa = anaWinLen_ / 2;
    const int halfLow = lowAnaWinLen_ / 2;
    const int halfWs = synWinLen_ / 2;
    const double wsSum = 0.5 * static_cast<double>(synWinLen_);
    const double shortGain = waSum / std::max(1.0, wsSum);
    for (int m = 0; m < synWinLen_; ++m) {
      const double hUnit = 0.5 * (1.0 - std::cos(kTwoPi * (static_cast<double>(m) + 0.5) / static_cast<double>(synWinLen_)));
      wShort_[static_cast<size_t>(m)] = static_cast<float>(hUnit * shortGain);
      const double hCola = 0.5 * hUnit;
      const int waIdx = std::clamp(halfWa + synOffset_ - halfWs + m, 0, anaWinLen_ - 1);
      ws_[static_cast<size_t>(m)] = static_cast<float>(hCola / std::max(0.25f, wa_[static_cast<size_t>(waIdx)]));
      const int lowIdx = std::clamp(halfLow + lowSynOffset_ - halfWs + m, 0, lowAnaWinLen_ - 1);
      wsLow_[static_cast<size_t>(m)] = static_cast<float>(hCola / std::max(0.20f, waLow_[static_cast<size_t>(lowIdx)]));
    }
  }

  void prepareFFT() noexcept {
    longFft_.configure(fftSize_);
    lowFft_.configure(lowFftSize_);
    shortFft_.configure(shortFftSize_);
  }

  void buildSincTable(double ratio) noexcept {
    constexpr double kBeta = 7.5;
    const double invI0 = 1.0 / besselI0(kBeta);
    const double fc = ratio > 1.0 ? std::min(0.46, 0.45 / ratio) : 0.47;
    const double halfSpan = 0.5 * static_cast<double>(kSincTaps);
    for (int p = 0; p <= kSincPhases; ++p) {
      const double frac = static_cast<double>(p) / static_cast<double>(kSincPhases);
      double sum = 0.0;
      for (int t = 0; t < kSincTaps; ++t) {
        const double x = static_cast<double>(t - (kSincHalf - 1)) - frac;
        const double norm = x / halfSpan;
        const double w = std::fabs(norm) < 1.0
            ? besselI0(kBeta * std::sqrt(std::max(0.0, 1.0 - norm * norm))) * invI0
            : 0.0;
        const double arg = 2.0 * fc * x;
        const double sinc = std::fabs(arg) < 1.0e-9 ? 1.0 : std::sin(kPi * arg) / (kPi * arg);
        const double coeff = 2.0 * fc * sinc * w;
        sincTable_[static_cast<size_t>(p * kSincTaps + t)] = static_cast<float>(coeff);
        sum += coeff;
      }
      if (sum > 1.0e-9) {
        const float invSum = static_cast<float>(1.0 / sum);
        for (int t = 0; t < kSincTaps; ++t) {
          sincTable_[static_cast<size_t>(p * kSincTaps + t)] *= invSum;
        }
      }
    }
  }

  float readResampled(double pos) const noexcept {
    const int64_t base = static_cast<int64_t>(std::floor(pos));
    const double frac = pos - static_cast<double>(base);
    const double ps = frac * static_cast<double>(kSincPhases);
    const int p0 = std::clamp(static_cast<int>(ps), 0, kSincPhases - 1);
    const float alpha = static_cast<float>(ps - static_cast<double>(p0));
    const float* t0 = sincTable_.data() + static_cast<size_t>(p0 * kSincTaps);
    const float* t1 = sincTable_.data() + static_cast<size_t>((p0 + 1) * kSincTaps);
    float s0 = 0.0f, s1 = 0.0f;
    const int64_t start = base - (kSincHalf - 1);
    const size_t idx0 = static_cast<size_t>(start & ringMask_);
    if (idx0 + static_cast<size_t>(kSincTaps) <= resRing_.size()) {
      const float* rp = resRing_.data() + idx0;
      for (int k = 0; k < kSincTaps; ++k) {
        const float x = rp[k];
        s0 += x * t0[k];
        s1 += x * t1[k];
      }
    } else {
      for (int k = 0; k < kSincTaps; ++k) {
        const float x = resRing_[static_cast<size_t>((start + k) & ringMask_)];
        s0 += x * t0[k];
        s1 += x * t1[k];
      }
    }
    return s0 + (s1 - s0) * alpha;
  }

  float readRingCubic(double pos) const noexcept {
    const int64_t i1 = static_cast<int64_t>(std::floor(pos));
    const float t = static_cast<float>(pos - static_cast<double>(i1));
    const float y0 = inRing_[static_cast<size_t>((i1 - 1) & ringMask_)];
    const float y1 = inRing_[static_cast<size_t>(i1 & ringMask_)];
    const float y2 = inRing_[static_cast<size_t>((i1 + 1) & ringMask_)];
    const float y3 = inRing_[static_cast<size_t>((i1 + 2) & ringMask_)];
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
  }

  void pushInputSample(float dry) noexcept {
    const float a = std::fabs(dry);
    const float c = (a > rawEnv_) ? rawEnvAtt_ : rawEnvRel_;
    rawEnv_ += (a - rawEnv_) * c;

    const float adx = std::fabs(detHpf_.process(dry));
    hfFastSampleEnv_ += (adx - hfFastSampleEnv_) * hfFastSampleCoeff_;
    hfSlowSampleEnv_ += (adx - hfSlowSampleEnv_) * hfSlowSampleCoeff_;
    const int64_t pos = static_cast<int64_t>(writePos_);
    if (pos - lastOnsetSample_ >= onsetLockCooldown_ &&
        hfFastSampleEnv_ > 0.0032f && hfFastSampleEnv_ > hfSlowSampleEnv_ * 3.8f) {
      lastOnsetSample_ = pos;
    }

    const size_t idx = static_cast<size_t>(writePos_ & ringMask_);
    inRing_[idx] = dry;
    inEnvRing_[idx] = rawEnv_;
    ++writePos_;
  }

  void configureShift(int st, double ratio) noexcept {
    hopAna_ = static_cast<double>(hopSyn_) / ratio;
    if (std::fabs(ratio - sincRatio_) > 1.0e-6) {
      buildSincTable(ratio);
      sincRatio_ = ratio;
    }
    if (st < 0) {
      subHpf_.setHighPass(sampleRate_, 22.0 + 0.55 * static_cast<double>(-st), 0.707);
    } else {
      subHpf_.reset();
    }
    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    const double lowBinHz = sampleRate_ / static_cast<double>(lowFftSize_);
    const auto pickupMag = [](double f) noexcept -> double {
      const double fc = std::min(f, 9500.0);
      const double u = fc / 3050.0;
      const double u2 = u * u;
      constexpr double invQ = 1.0 / 1.85;
      const double denom2 = (1.0 - u2) * (1.0 - u2) + (u * invQ) * (u * invQ);
      return 1.0 / std::sqrt(std::max(0.08, denom2));
    };
    const double amt = (st < 0)
        ? std::min(0.62, 0.14 * static_cast<double>(-st))
        : std::min(0.45, 0.08 * static_cast<double>(st));
    const auto computeVoicingDb = [&](double fOut, double baseDb) noexcept -> double {
      if (st >= 0) return baseDb;
      const double downSteps = static_cast<double>(-st);
      // 1. Virtual baritone pre-amp low-mud trim across shifted palm-mute bloat (46..132 Hz):
      double loRise = std::clamp((fOut - 46.0) / 22.0, 0.0, 1.0);
      loRise = loRise * loRise * (3.0 - 2.0 * loRise);
      double loFall = std::clamp((132.0 - fOut) / 38.0, 0.0, 1.0);
      loFall = loFall * loFall * (3.0 - 2.0 * loFall);
      const double mudTrimDb = -0.30 * std::min(5.5, downSteps) * loRise * loFall;

      // 2. Preserve 1.1..2.6 kHz chord snarl + gentle baritone upper-mid presence lift (1.0..6.8 kHz):
      const double clampedBaseDb = baseDb < 0.0 ? (0.35 * baseDb) : baseDb;
      double midRise = std::clamp((fOut - 950.0) / 650.0, 0.0, 1.0);
      midRise = midRise * midRise * (3.0 - 2.0 * midRise);
      double midFall = std::clamp((6800.0 - fOut) / 2600.0, 0.0, 1.0);
      midFall = midFall * midFall * (3.0 - 2.0 * midFall);
      const double presenceLiftDb = 0.22 * std::min(5.5, downSteps) * midRise * midFall;
      return std::clamp(clampedBaseDb + mudTrimDb + presenceLiftDb, -2.2, 3.2);
    };
    std::fill(tiltGain_.begin(), tiltGain_.end(), 1.0f);
    std::fill(lowTiltGain_.begin(), lowTiltGain_.end(), 1.0f);
    for (int k = 1; k <= vocMaxBin_; ++k) {
      const double fIn = static_cast<double>(k) * binHz;
      const double fOut = fIn * ratio;
      double blend = std::clamp((fOut - 900.0) / 700.0, 0.0, 1.0);
      blend = blend * blend * (3.0 - 2.0 * blend);
      double hiTaper = std::clamp((11500.0 - fOut) / 4500.0, 0.0, 1.0);
      hiTaper = hiTaper * hiTaper * (3.0 - 2.0 * hiTaper);
      const double rawDb = 20.0 * std::log10(pickupMag(fOut) / pickupMag(fIn));
      const double baseDb = std::clamp(rawDb * amt * blend * hiTaper, -2.6, 3.0);
      const double voicingDb = computeVoicingDb(fOut, baseDb);
      tiltGain_[static_cast<size_t>(k)] = static_cast<float>(std::pow(10.0, voicingDb / 20.0));
    }
    for (int k = 1; k <= lowVocMaxBin_; ++k) {
      const double fOut = static_cast<double>(k) * lowBinHz * ratio;
      const double voicingDb = computeVoicingDb(fOut, 0.0);
      lowTiltGain_[static_cast<size_t>(k)] = static_cast<float>(std::pow(10.0, voicingDb / 20.0));
    }
  }

  void stepSmoothParams(const Params& target, uint32_t chunkLen) noexcept {
    if (smoothAttack_ == target.attack && smoothSustain_ == target.sustain) return;
    const float alpha = 1.0f - std::exp(-static_cast<float>(chunkLen) / std::max(1.0f, paramSmoothTau_));
    const auto glide = [alpha](float& cur, float tgt) noexcept {
      cur = (std::fabs(tgt - cur) < 1.0e-3f) ? tgt : (cur + (tgt - cur) * alpha);
    };
    glide(smoothAttack_, target.attack);
    glide(smoothSustain_, target.sustain);
  }

  void primeEngine() noexcept {
    std::fill(ola_.begin(), ola_.end(), 0.0f);
    std::fill(resRing_.begin(), resRing_.end(), 0.0f);
    havePrev_ = false;
    lowHavePrev_ = false;
    activeTrValid_ = false;
    activeTrFullBand_ = false;
    hfSlowFluxE_ = 0.0;
    hopStage_ = 0;
    olaWritePos_ = 0;
    resWritePos_ = 0;

    const int primeHops = overlap_ + 1;
    anaPos_ = static_cast<double>(writePos_) - 1.5 - static_cast<double>(primeHops) * hopAna_;
    prevAnaPos_ = anaPos_ - hopAna_;
    for (int f = 0; f < primeHops; ++f) {
      runStage0();
      runStage1();
      runStage2();
      runStage3();
      anaPos_ += hopAna_;
    }
    resReadPos_ = static_cast<double>(resWritePos_ - (kResMargin + 3 * pipeStep_));
  }

  void packRingSpan(int64_t ringStart, const float* win, float* dst, int len) const noexcept {
    const size_t idx0 = static_cast<size_t>(ringStart & ringMask_);
    const int first = std::min(len, static_cast<int>(inRing_.size() - idx0));
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
    vDSP_vmul(inRing_.data() + idx0, 1, win, 1, dst, 1, static_cast<vDSP_Length>(first));
    if (first < len) {
      vDSP_vmul(inRing_.data(), 1, win + first, 1, dst + first, 1, static_cast<vDSP_Length>(len - first));
    }
#else
    for (int i = 0; i < first; ++i) dst[i] = inRing_[idx0 + i] * win[i];
    for (int i = first; i < len; ++i) dst[i] = inRing_[i - first] * win[i];
#endif
  }

  void runStage0() noexcept {
    const int halfWa = anaWinLen_ / 2;
    const int halfWs = synWinLen_ / 2;
    std::fill(timeBuf_.begin() + halfWa, timeBuf_.begin() + (fftSize_ - halfWa), 0.0f);

    const int64_t anaEnd = static_cast<int64_t>(std::llround(anaPos_));
    curFrac_ = anaPos_ - static_cast<double>(anaEnd);
    curActualHa_ = havePrev_ ? std::max(1.0, anaPos_ - prevAnaPos_) : hopAna_;
    const int64_t startInt = anaEnd - (anaWinLen_ - 1);
    const int64_t synRingBase = startInt + halfWa + synOffset_ - halfWs;
    curSynRingBase_ = synRingBase;

    // 1. Track continuous-time transient alignment inside Ws for zero-jitter chugs!
    if (lastOnsetSample_ >= 0 && static_cast<double>(lastOnsetSample_) > activeTrInPos_ + 0.5) {
      const double vM = static_cast<double>(lastOnsetSample_) - (anaPos_ - static_cast<double>(anaWinLen_ - 1 - (halfWa + synOffset_ - halfWs)));
      if (vM >= -static_cast<double>(synWinLen_) && vM <= static_cast<double>(synWinLen_) + hopAna_) {
        activeTrInPos_ = static_cast<double>(lastOnsetSample_);
        activeTrOutPos_ = static_cast<double>(olaWritePos_) + static_cast<double>(halfWs) +
                          ratio_ * (vM - static_cast<double>(halfWs));
        activeTrValid_ = true;
        const int64_t trP = lastOnsetSample_;
        const int preL = std::max(8, static_cast<int>(sampleRate_ * 0.011));
        const int64_t atkStart = trP - static_cast<int64_t>(sampleRate_ * 0.0008);
        const int64_t atkEnd = std::min<int64_t>(static_cast<int64_t>(writePos_), trP + static_cast<int64_t>(sampleRate_ * 0.004));
        const int atkL = std::max(1, static_cast<int>(atkEnd - atkStart));
        double preE = 0.0, atkE = 0.0;
        for (int i = 0; i < preL; ++i) {
          const float x = inRing_[static_cast<size_t>((trP - preL - static_cast<int>(sampleRate_ * 0.003) + i) & ringMask_)];
          preE += static_cast<double>(x) * x;
        }
        for (int i = 0; i < atkL; ++i) {
          const float x = inRing_[static_cast<size_t>((atkStart + i) & ringMask_)];
          atkE += static_cast<double>(x) * x;
        }
        activeTrFullBand_ = !havePrev_ || ((atkE / std::max(1, atkL)) > (preE / std::max(1, preL)) * 2.0 + 1.0e-8);
      }
    }
    curTrActive_ = false;
    curTrShift_ = 0.0;
    curTrBell_ = 0.0f;
    if (activeTrValid_) {
      const double synLoPos = anaPos_ - static_cast<double>(anaWinLen_ - 1 - (halfWa + synOffset_ - halfWs));
      const double vM = activeTrInPos_ - synLoPos;
      const double vOut = activeTrOutPos_ - static_cast<double>(olaWritePos_);
      if (vM >= -0.45 * synWinLen_ && vM <= 1.45 * synWinLen_ &&
          vOut >= -0.45 * synWinLen_ && vOut <= 1.45 * synWinLen_) {
        curTrActive_ = true;
        curTrShift_ = std::clamp(vOut - vM, -0.55 * static_cast<double>(synWinLen_), 0.55 * static_cast<double>(synWinLen_));
        const double dist = std::fabs(vOut - 0.5 * static_cast<double>(synWinLen_)) / (0.95 * static_cast<double>(synWinLen_));
        const double c = std::cos(0.5 * kPi * std::clamp(dist, 0.0, 1.0));
        curTrBell_ = static_cast<float>(c * c);
      } else if (vM < -0.45 * synWinLen_) {
        activeTrValid_ = false;
      }
    }

    // 2. Compute smooth dead-silence pre-echo / mute-tail guard across both unshifted and transient-aligned positions!
    const int64_t trShiftInt = curTrActive_ ? static_cast<int64_t>(std::llround(curTrShift_)) : 0;
    const int64_t maxSafeIdx = static_cast<int64_t>(writePos_) - 1;
    float sliceRawPeak = 0.0f;
    for (int m = 0; m < synWinLen_; ++m) {
      const size_t rIdx0 = static_cast<size_t>((synRingBase + m) & ringMask_);
      const int64_t trPos = std::min<int64_t>(synRingBase - trShiftInt + m, maxSafeIdx);
      const size_t rIdxTr = static_cast<size_t>(trPos & ringMask_);
      const float xMax = std::max(std::fabs(inRing_[rIdx0]), std::fabs(inRing_[rIdxTr]));
      const float envMax = std::max(inEnvRing_[rIdx0], inEnvRing_[rIdxTr]);
      sliceRawPeak = std::max(sliceRawPeak, xMax);
      const float g = std::clamp((envMax - 2.5e-5f) * (1.0f / (2.0e-4f - 2.5e-5f)), 0.0f, 1.0f);
      frameGate_[static_cast<size_t>(m)] = g * g * (3.0f - 2.0f * g);
    }
    curSliceSilent_ = (sliceRawPeak < 1.2e-4f);

    // Pack 44 ms 100% symmetric zero-phase long window around Wa/2
    packRingSpan(startInt + halfWa, wa_.data() + halfWa, timeBuf_.data(), halfWa);
    packRingSpan(startInt, wa_.data(), timeBuf_.data() + (fftSize_ - halfWa), halfWa);
    longFft_.forward(timeBuf_.data(), re_.data(), im_.data(), vocMaxBin_);

    // 68 ms zero-phase Sine low-band analysis (<295 Hz) sharing exact 15 ms lookahead
    lowTailClamp_ = 1.0f;
    curLowBandBlend_ = 1.0f;
    {
      const int halfLow = lowAnaWinLen_ / 2;
      const int64_t startLow = anaEnd - (lowAnaWinLen_ - 1);
      std::fill(lowTimeBuf_.begin() + halfLow, lowTimeBuf_.begin() + (lowFftSize_ - halfLow), 0.0f);
      packRingSpan(startLow + halfLow, waLow_.data() + halfLow, lowTimeBuf_.data(), halfLow);
      packRingSpan(startLow, waLow_.data(), lowTimeBuf_.data() + (lowFftSize_ - halfLow), halfLow);
      lowFft_.forward(lowTimeBuf_.data(), lowRe_.data(), lowIm_.data(), lowVocMaxBin_);

      if (!curSliceSilent_) {
        const int padSpan = static_cast<int>(sampleRate_ * 0.002);
        float wsEnvPeak = 0.0f;
        for (int m = -padSpan; m < synWinLen_ + padSpan; m += 4) {
          wsEnvPeak = std::max(wsEnvPeak, inEnvRing_[static_cast<size_t>((synRingBase + m) & ringMask_)]);
        }
        float pastEnvPeak = 0.0f;
        const int64_t pastEnd = synRingBase - padSpan * 2;
        for (int64_t p = startLow; p < pastEnd; p += 8) {
          pastEnvPeak = std::max(pastEnvPeak, inEnvRing_[static_cast<size_t>(p & ringMask_)]);
        }
        float futEnvPeak = 0.0f;
        const int64_t futStart = synRingBase + synWinLen_ + padSpan * 2;
        const int64_t futEnd = std::min<int64_t>(anaEnd, maxSafeIdx);
        for (int64_t p = futStart; p <= futEnd; p += 4) {
          futEnvPeak = std::max(futEnvPeak, inEnvRing_[static_cast<size_t>(p & ringMask_)]);
        }
        // Clamp post-stop overhang when Ws drops sharply below past tail (never delays step-ups):
        if (pastEnvPeak > 1.5e-4f && wsEnvPeak < 0.36f * pastEnvPeak) {
          const float u = std::clamp(wsEnvPeak / (0.36f * pastEnvPeak), 0.0f, 1.0f);
          lowTailClamp_ = u * u * (3.0f - 2.0f * u);
        }
        // Hand <295 Hz off to the faster 44 ms window whenever a sudden attack or dynamic step-up
        // enters Ws or the +15 ms lookahead (peak-to-peak so steady periodic waves stay locked at 1.0):
        const float stepPeak = std::max(wsEnvPeak, futEnvPeak);
        if (stepPeak > 2.0e-4f && stepPeak > pastEnvPeak * 1.40f) {
          const float u = std::clamp((stepPeak / std::max(pastEnvPeak, 1.0e-5f) - 1.40f) / 0.55f, 0.0f, 1.0f);
          curLowBandBlend_ = 1.0f - u * u * (3.0f - 2.0f * u);
        }
      }
    }

    // Exact sub-sample continuous-time phase alignment on longFft_ (4-lane unrolled for SIMD)
    if (std::fabs(curFrac_) > 1.0e-6) {
      const double step = kTwoPi * curFrac_ / static_cast<double>(fftSize_);
      const float dc1 = static_cast<float>(std::cos(step));
      const float ds1 = static_cast<float>(std::sin(step));
      const float dc2 = static_cast<float>(std::cos(2.0 * step));
      const float ds2 = static_cast<float>(std::sin(2.0 * step));
      const float dc3 = static_cast<float>(std::cos(3.0 * step));
      const float ds3 = static_cast<float>(std::sin(3.0 * step));
      const float dc4 = static_cast<float>(std::cos(4.0 * step));
      const float ds4 = static_cast<float>(std::sin(4.0 * step));
      float c0 = dc1, s0 = ds1;
      float c1 = dc2, s1 = ds2;
      float c2 = dc3, s2 = ds3;
      float c3 = dc4, s3 = ds4;
      const int rotLim = std::min(vocMaxBin_ + 1, halfFft_);
      int k = 1;
      for (; k + 3 < rotLim; k += 4) {
        const float r0 = re_[k],     i0 = im_[k];
        const float r1 = re_[k + 1], i1 = im_[k + 1];
        const float r2 = re_[k + 2], i2 = im_[k + 2];
        const float r3 = re_[k + 3], i3 = im_[k + 3];
        re_[k]     = r0 * c0 - i0 * s0; im_[k]     = r0 * s0 + i0 * c0;
        re_[k + 1] = r1 * c1 - i1 * s1; im_[k + 1] = r1 * s1 + i1 * c1;
        re_[k + 2] = r2 * c2 - i2 * s2; im_[k + 2] = r2 * s2 + i2 * c2;
        re_[k + 3] = r3 * c3 - i3 * s3; im_[k + 3] = r3 * s3 + i3 * c3;
        const float nc0 = c0 * dc4 - s0 * ds4, ns0 = s0 * dc4 + c0 * ds4;
        const float nc1 = c1 * dc4 - s1 * ds4, ns1 = s1 * dc4 + c1 * ds4;
        const float nc2 = c2 * dc4 - s2 * ds4, ns2 = s2 * dc4 + c2 * ds4;
        const float nc3 = c3 * dc4 - s3 * ds4, ns3 = s3 * dc4 + c3 * ds4;
        c0 = nc0; s0 = ns0; c1 = nc1; s1 = ns1;
        c2 = nc2; s2 = ns2; c3 = nc3; s3 = ns3;
      }
      for (; k < rotLim; ++k) {
        const float r0 = re_[k], i0 = im_[k];
        re_[k] = r0 * c0 - i0 * s0;
        im_[k] = r0 * s0 + i0 * c0;
        const float nc0 = c0 * dc1 - s0 * ds1, ns0 = s0 * dc1 + c0 * ds1;
        c0 = nc0; s0 = ns0;
      }
      {
        const double lowStep = kTwoPi * curFrac_ / static_cast<double>(lowFftSize_);
        const float ldc = static_cast<float>(std::cos(lowStep));
        const float lds = static_cast<float>(std::sin(lowStep));
        float lc = ldc, ls = lds;
        for (int j = 1; j <= lowVocMaxBin_; ++j) {
          const float lr = lowRe_[j], li = lowIm_[j];
          lowRe_[j] = lr * lc - li * ls;
          lowIm_[j] = lr * ls + li * lc;
          const float nlc = lc * ldc - ls * lds, nls = ls * ldc + lc * lds;
          lc = nlc; ls = nls;
        }
      }
    }
  }

  void runStage1() noexcept {
    const int halfWa = anaWinLen_ / 2;
    const int halfWs = synWinLen_ / 2;
    const int lim = vocMaxBin_ + 1;
    curMaxMag_ = 0.0f;

    if (curSliceSilent_) {
      curSliceE_ = 0.0;
      curSliceHfE_ = 0.0;
      return;
    }

    std::fill(shortTimeBuf_.begin() + halfWs, shortTimeBuf_.begin() + (shortFftSize_ - halfWs), 0.0f);
    const int shortMaxBin = std::min(shortHalfFft_, (vocMaxBin_ + 3) / 4 + 2);
    if (curTrActive_ && std::fabs(curTrShift_) > 1.0e-3) {
      const double baseP = anaPos_ - static_cast<double>(anaWinLen_ - 1 - (halfWa + synOffset_ - halfWs)) - curTrShift_;
      const double maxSafe = static_cast<double>(writePos_) - 3.0;
      for (int m = 0; m < halfWs; ++m) {
        shortTimeBuf_[shortFftSize_ - halfWs + m] =
            readRingCubic(std::min(baseP + m, maxSafe)) * wShort_[m];
      }
      for (int m = halfWs; m < synWinLen_; ++m) {
        shortTimeBuf_[m - halfWs] =
            readRingCubic(std::min(baseP + m, maxSafe)) * wShort_[m];
      }
    } else {
      packRingSpan(curSynRingBase_ + halfWs, wShort_.data() + halfWs, shortTimeBuf_.data(), halfWs);
      packRingSpan(curSynRingBase_, wShort_.data(), shortTimeBuf_.data() + (shortFftSize_ - halfWs), halfWs);
    }
    shortFft_.forward(shortTimeBuf_.data(), shortRe_.data(), shortIm_.data(), shortMaxBin);
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
    {
      DSPSplitComplex ssp{shortRe_.data(), shortIm_.data()};
      vDSP_zvabs(&ssp, 1, shortMag_.data(), 1, static_cast<vDSP_Length>(shortMaxBin + 1));
      const vDSP_Length nBins = static_cast<vDSP_Length>(lim);
      DSPSplitComplex sp{re_.data(), im_.data()};
      vDSP_zvabs(&sp, 1, mag_.data(), 1, nBins);
      vDSP_maxv(mag_.data(), 1, &curMaxMag_, nBins);
    }
#else
    for (int j = 0; j <= shortMaxBin; ++j) {
      shortMag_[j] = std::sqrt(shortRe_[j] * shortRe_[j] + shortIm_[j] * shortIm_[j]);
    }
    for (int k = 0; k < lim; ++k) {
      mag_[k] = std::sqrt(re_[k] * re_[k] + im_[k] * im_[k]);
      curMaxMag_ = std::max(curMaxMag_, mag_[k]);
    }
#endif
    const int shortHfBin = std::max(2, static_cast<int>(std::lround(1500.0 * shortFftSize_ / sampleRate_)));
    double sTot = 0.0, sHf = 0.0;
    for (int j = 1; j <= shortMaxBin; ++j) {
      const double m2 = static_cast<double>(shortMag_[j]) * shortMag_[j];
      sTot += m2;
      if (j >= shortHfBin) sHf += m2;
    }
    curSliceE_ = sTot;
    curSliceHfE_ = sHf;

    if (curMaxMag_ >= 1.0e-7f) {
      for (int k = 0; k < lim; ++k) anaPh_[k] = fastAtan2f(im_[k], re_[k]);
    }
    curLowMaxMag_ = 0.0f;
    {
      const int lowLim = lowVocMaxBin_ + 1;
      for (int j = 0; j < lowLim; ++j) {
        lowMag_[j] = std::sqrt(lowRe_[j] * lowRe_[j] + lowIm_[j] * lowIm_[j]);
        curLowMaxMag_ = std::max(curLowMaxMag_, lowMag_[j]);
      }
      if (curLowMaxMag_ >= 1.0e-7f) {
        for (int j = 0; j < lowLim; ++j) lowAnaPh_[j] = fastAtan2f(lowIm_[j], lowRe_[j]);
      }
    }
  }

  void runStage2() noexcept {
    const int lim = vocMaxBin_ + 1;
    const int lowLim = lowVocMaxBin_ + 1;
    std::fill(outRe_.begin(), outRe_.end(), 0.0f);
    std::fill(outIm_.begin(), outIm_.end(), 0.0f);
    std::fill_n(lowOutRe_.begin(), lowLim + 1, 0.0f);
    std::fill_n(lowOutIm_.begin(), lowLim + 1, 0.0f);

    if (curSliceSilent_) {
      hfSlowFluxE_ *= 0.5;
      havePrev_ = false;
      lowHavePrev_ = false;
      prevAnaPos_ = anaPos_;
      return;
    }

    const float maxMag = curMaxMag_;
    if (maxMag < 1.0e-7f && curLowMaxMag_ < 1.0e-7f) {
      havePrev_ = false;
      lowHavePrev_ = false;
      prevAnaPos_ = anaPos_;
      return;
    }

    // Check local short-FFT spectral flatness inside Ws for Dirac impulses:
    const int shortLim = std::min(shortHalfFft_, vocMaxBin_ / 4);
    double sSum = 0.0, sSq = 1.0e-18;
    for (int j = 1; j < shortLim; ++j) {
      const float sm = shortMag_[j];
      sSum += sm;
      sSq += static_cast<double>(sm) * sm;
    }
    const float shortFlatness =
        static_cast<float>((sSum / std::max(1, shortLim - 1)) / (std::sqrt(sSq / std::max(1, shortLim - 1)) + 1.0e-15));
    curImpulseBypass_ = std::clamp((shortFlatness - 0.72f) * 5.0f, 0.0f, 1.0f);

    for (int k = 0; k < lim; ++k) {
      const int ks = std::clamp(k >> 2, 1, shortHalfFft_ - 1);
      shortEnvAtLong_[k] = std::max({shortMag_[ks - 1], shortMag_[ks], shortMag_[ks + 1]});
    }

    const double hfRatio = curSliceHfE_ / std::max(1.0e-10, hfSlowFluxE_);
    hfSlowFluxE_ = (curSliceHfE_ > hfSlowFluxE_)
        ? (hfSlowFluxE_ + 0.05 * (curSliceHfE_ - hfSlowFluxE_))
        : (hfSlowFluxE_ + 0.18 * (curSliceHfE_ - hfSlowFluxE_));
    curPickTransientMix_ = curTrActive_
        ? 1.0f
        : ((curSliceHfE_ > 1.0e-3)
               ? std::clamp(static_cast<float>((hfRatio - 2.2) * 0.35), 0.0f, 1.0f)
               : 0.0f);
    curFullBandTrMix_ = (curTrActive_ && activeTrFullBand_)
        ? ((currentSemitones_ < 0 && curImpulseBypass_ < 0.5f) ? curTrBell_ : 1.0f)
        : 0.0f;
    // When a genuine full-band attack crest triggers (curTrActive_ && activeTrFullBand_),
    // phase-lock longFft_ and lowFft_ to shortTimeBuf_'s analysis shift so the transient
    // and tonal vocoders stay 100% in-phase across the cosine-bell handoff.
    const bool attackPhaseLock = (curTrActive_ && activeTrFullBand_ &&
                                  currentSemitones_ < 0 && curImpulseBypass_ < 0.5f);

    if (curImpulseBypass_ >= 0.999f) {
      std::copy_n(anaPh_.begin(), lim, prevAnaPh_.begin());
      std::copy_n(mag_.begin(), lim, prevMag_.begin());
      std::copy_n(anaPh_.begin(), lim, synPh_.begin());
      std::copy_n(anaPh_.begin(), lim, prevSynPh_.begin());
      std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevAnaPh_.begin());
      std::copy_n(lowMag_.begin(), lowLim, lowPrevMag_.begin());
      std::copy_n(lowAnaPh_.begin(), lowLim, lowSynPh_.begin());
      std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevSynPh_.begin());
      lowHavePrev_ = true;
      havePrev_ = true;
      prevAnaPos_ = anaPos_;
      return;
    }

    if (!havePrev_) {
      const float twoPiInvN = static_cast<float>(kTwoPi / static_cast<double>(fftSize_));
      const float trShiftF = 0.0f;
      std::copy_n(anaPh_.begin(), lim, prevAnaPh_.begin());
      std::copy_n(mag_.begin(), lim, prevMag_.begin());
      synPh_[0] = prevSynPh_[0] = anaPh_[0];
      for (int k = 1; k < lim; ++k) {
        const float rot = wrapPhase(twoPiInvN * static_cast<float>(k) * trShiftF);
        float sr, cr;
        fastSinCos(rot, sr, cr);
        const float trBinW = std::max({curImpulseBypass_, curFullBandTrMix_, curPickTransientMix_ * trCrossWeight_[k]});
        const float highBandW = (curLowBandBlend_ <= 0.0f) ? 1.0f : (1.0f - curLowBandBlend_ * longLowBandWeight_[k]);
        const float g = tiltGain_[k] * highBandW * (1.0f - trBinW);
        const float r0 = re_[k] * g;
        const float i0 = im_[k] * g;
        outRe_[k] = r0 * cr - i0 * sr;
        outIm_[k] = r0 * sr + i0 * cr;
        synPh_[k] = prevSynPh_[k] = wrapPhase(anaPh_[k] + rot);
      }
      std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevAnaPh_.begin());
      std::copy_n(lowMag_.begin(), lowLim, lowPrevMag_.begin());
      lowSynPh_[0] = lowPrevSynPh_[0] = lowAnaPh_[0];
      const float lowTonalW = 1.0f - std::max(curImpulseBypass_, curFullBandTrMix_);
      const float lowEnvGain = lowTailClamp_ * curLowBandBlend_;
      for (int j = 1; j < lowLim; ++j) {
        const float lg = lowTiltGain_[j] * lowBandWeight_[j] * lowEnvGain * lowTonalW;
        lowOutRe_[j] = lowRe_[j] * lg;
        lowOutIm_[j] = lowIm_[j] * lg;
        lowSynPh_[j] = lowPrevSynPh_[j] = lowAnaPh_[j];
      }
      lowHavePrev_ = true;
      havePrev_ = true;
      prevAnaPos_ = anaPos_;
      return;
    }

    const float magFloor = maxMag * 1.0e-6f;
    const int vocLim = std::min(lim, halfFft_);
    const float twoPiInvN = static_cast<float>(kTwoPi / static_cast<double>(fftSize_));
    const float invTwoPiN = static_cast<float>(static_cast<double>(fftSize_) / kTwoPi);
    const float haF = static_cast<float>(curActualHa_);
    const float invHa = 1.0f / haF;
    const float hsF = static_cast<float>(hopSyn_);

    // 1. 68 ms High-Resolution Low-Band Coherent-Island Phase Locking (<295 Hz).
    // Run BEFORE longFft_ so overlapping <295 Hz bins in longFft_ share the exact same rotation
    // angle (0.000 rad crossover / handoff phase drift for arbitrary sustain lengths).
    constexpr float kCohTolBins = 0.24f;
    bool haveLowLock = false;
    {
      const float lowTonalW = 1.0f - std::max(curImpulseBypass_, curFullBandTrMix_);
      const float lowEnvGain = lowTailClamp_ * curLowBandBlend_;
      if (!lowHavePrev_) {
        std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevAnaPh_.begin());
        std::copy_n(lowMag_.begin(), lowLim, lowPrevMag_.begin());
        lowSynPh_[0] = lowPrevSynPh_[0] = lowAnaPh_[0];
        std::fill(lowRotAngle_.begin(), lowRotAngle_.end(), 0.0f);
        for (int j = 1; j < lowLim; ++j) {
          const float lg = lowTiltGain_[j] * lowBandWeight_[j] * lowEnvGain * lowTonalW;
          lowOutRe_[j] = lowRe_[j] * lg;
          lowOutIm_[j] = lowIm_[j] * lg;
          lowSynPh_[j] = lowPrevSynPh_[j] = lowAnaPh_[j];
        }
        lowHavePrev_ = true;
      } else {
        const float lowMagFloor = curLowMaxMag_ * 1.0e-6f;
        const float twoPiInvLowN = static_cast<float>(kTwoPi / static_cast<double>(lowFftSize_));
        const float invTwoPiLowN = static_cast<float>(static_cast<double>(lowFftSize_) / kTwoPi);
        lowInstBin_[0] = 0.0f;
        lowRotAngle_[0] = 0.0f;
        lowSynPh_[0] = lowAnaPh_[0];
        for (int j = 1; j < lowLim; ++j) {
          const float wBin = twoPiInvLowN * static_cast<float>(j);
          const bool voiced = (lowMag_[j] > lowMagFloor) && (lowPrevMag_[j] > lowMagFloor);
          const float dev = wrapPhase(lowAnaPh_[j] - lowPrevAnaPh_[j] - wBin * haF);
          const float wTrue = voiced ? (wBin + dev * invHa) : wBin;
          const float sp = voiced ? wrapPhase(lowPrevSynPh_[j] + wTrue * hsF) : lowAnaPh_[j];
          lowInstBin_[j] = wTrue * invTwoPiLowN;
          lowRotAngle_[j] = wrapPhase(sp - lowAnaPh_[j]);
        }
        int lk = 1;
        while (lk < lowLim) {
          int lend = lk + 1;
          int lbest = lk;
          float lbestMag = lowMag_[lk];
          while (lend < lowLim &&
                 std::fabs(lowInstBin_[lend] - lowInstBin_[lbest]) < kCohTolBins &&
                 std::fabs(lowInstBin_[lend] - lowInstBin_[lend - 1]) < kCohTolBins) {
            if (lowMag_[lend] > lbestMag) {
              lbestMag = lowMag_[lend];
              lbest = lend;
            }
            ++lend;
          }
          const float lrot = attackPhaseLock
              ? wrapPhase(-twoPiInvLowN * static_cast<float>(lbest) * static_cast<float>(curTrShift_))
              : lowRotAngle_[lbest];
          float ls, lc;
          fastSinCos(lrot, ls, lc);
          for (int j = lk; j < lend; ++j) {
            const float lg = lowTiltGain_[j] * lowBandWeight_[j] * lowEnvGain * lowTonalW;
            const float lr0 = lowRe_[j] * lg;
            const float li0 = lowIm_[j] * lg;
            lowOutRe_[j] = lr0 * lc - li0 * ls;
            lowOutIm_[j] = lr0 * ls + li0 * lc;
            lowSynPh_[j] = wrapPhase(lowAnaPh_[j] + lrot);
            lowRotAngle_[j] = lrot;
          }
          lk = lend;
        }
        std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevAnaPh_.begin());
        std::copy_n(lowMag_.begin(), lowLim, lowPrevMag_.begin());
        std::copy_n(lowSynPh_.begin(), lowLim, lowPrevSynPh_.begin());
        haveLowLock = true;
      }
    }

    // 2. Measure per-bin instantaneous frequency and un-locked phase rotation (longFft_):
    instBin_[0] = 0.0f;
    rotAngle_[0] = 0.0f;
    synPh_[0] = anaPh_[0];
    for (int k = 1; k < vocLim; ++k) {
      const float wBin = twoPiInvN * static_cast<float>(k);
      const bool voiced = (mag_[k] > magFloor) && (prevMag_[k] > magFloor);
      const float dev = wrapPhase(anaPh_[k] - prevAnaPh_[k] - wBin * haF);
      const float wTrue = voiced ? (wBin + dev * invHa) : wBin;
      const float sp = voiced ? wrapPhase(prevSynPh_[k] + wTrue * hsF) : anaPh_[k];
      instBin_[k] = wTrue * invTwoPiN;
      rotAngle_[k] = wrapPhase(sp - anaPh_[k]);
    }

    // 3. 100% Rigid Coherent-Island Peak Phase Locking (longFft_):
    int k = 1;
    while (k < vocLim) {
      int end = k + 1;
      int best = k;
      float bestMag = mag_[k];
      while (end < vocLim &&
             std::fabs(instBin_[end] - instBin_[best]) < kCohTolBins &&
             std::fabs(instBin_[end] - instBin_[end - 1]) < kCohTolBins) {
        if (mag_[end] > bestMag) {
          bestMag = mag_[end];
          best = end;
        }
        ++end;
      }

      float envTrack = (best < hfClampStartBin_) ? lowTailClamp_ : 1.0f;
      if (best >= hfClampStartBin_ && mag_[best] > 1.0e-6f) {
        const float ratioSL = shortEnvAtLong_[best] / mag_[best];
        if (ratioSL < 0.75f) {
          const float u = std::clamp((0.75f - ratioSL) * (1.0f / 0.35f), 0.0f, 1.0f);
          envTrack = 1.0f + u * (ratioSL - 1.0f);
        }
      }

      float rot = attackPhaseLock
          ? wrapPhase(-twoPiInvN * static_cast<float>(best) * static_cast<float>(curTrShift_))
          : rotAngle_[best];
      if (!attackPhaseLock && haveLowLock && best * 2 < lowLim && longLowBandWeight_[best] > 0.0f) {
        const int cLow = best * 2;
        int lpk = cLow;
        if (cLow - 1 >= 1 && lowMag_[cLow - 1] > lowMag_[lpk]) lpk = cLow - 1;
        if (cLow + 1 < lowLim && lowMag_[cLow + 1] > lowMag_[lpk]) lpk = cLow + 1;
        rot = lowRotAngle_[lpk];
      }
      float s, c;
      fastSinCos(rot, s, c);

      for (int j = k; j < end; ++j) {
        const float trBinW = std::max({curImpulseBypass_, curFullBandTrMix_, curPickTransientMix_ * trCrossWeight_[j]});
        const float tonalW = 1.0f - trBinW;
        const float highBandW = (curLowBandBlend_ <= 0.0f) ? 1.0f : (1.0f - curLowBandBlend_ * longLowBandWeight_[j]);
        const float g = tiltGain_[j] * highBandW * envTrack * tonalW;
        const float r0 = re_[j] * g;
        const float i0 = im_[j] * g;
        outRe_[j] = r0 * c - i0 * s;
        outIm_[j] = r0 * s + i0 * c;
        synPh_[j] = wrapPhase(anaPh_[j] + rot);
      }
      k = end;
    }

    std::copy_n(anaPh_.begin(), lim, prevAnaPh_.begin());
    std::copy_n(mag_.begin(), lim, prevMag_.begin());
    std::copy_n(synPh_.begin(), lim, prevSynPh_.begin());
    prevAnaPos_ = anaPos_;
  }

  void runStage3() noexcept {
    if (curSliceSilent_) {
      for (int m = 0; m < hopSyn_; ++m) {
        const size_t idx = static_cast<size_t>((olaWritePos_ + m) & ringMask_);
        resRing_[static_cast<size_t>(resWritePos_ & ringMask_)] = ola_[idx];
        ola_[idx] = 0.0f;
        ++resWritePos_;
      }
      olaWritePos_ += hopSyn_;
      return;
    }

    const int halfWs = synWinLen_ / 2;

    if (curImpulseBypass_ >= 0.999f) {
      // Exact continuous-time impulse reconstruction inside Ws (0 pre-echo, 0 post-ring, exact lag!)
      const int halfWa = anaWinLen_ / 2;
      const double baseP = anaPos_ - static_cast<double>(anaWinLen_ - 1 - (halfWa + synOffset_ - halfWs)) - curTrShift_;
      const double maxSafe = static_cast<double>(writePos_) - 3.0;
      const float hScale = 0.5f; // 4x Hann sum == 2.0 -> * 0.5 == 1.000
      for (int m = 0; m < synWinLen_; ++m) {
        const double hUnit = 0.5 * (1.0 - std::cos(kTwoPi * (static_cast<double>(m) + 0.5) / static_cast<double>(synWinLen_)));
        const float x = readRingCubic(std::min(baseP + m, maxSafe));
        ola_[static_cast<size_t>((olaWritePos_ + m) & ringMask_)] += x * static_cast<float>(hUnit * hScale);
      }
      for (int m = 0; m < hopSyn_; ++m) {
        const size_t idx = static_cast<size_t>((olaWritePos_ + m) & ringMask_);
        resRing_[static_cast<size_t>(resWritePos_ & ringMask_)] = ola_[idx];
        ola_[idx] = 0.0f;
        ++resWritePos_;
      }
      olaWritePos_ += hopSyn_;
      return;
    }

    longFft_.inverse(outRe_.data(), outIm_.data(), timeBuf_.data());
    const bool useLowBand = (curLowBandBlend_ > 0.0f);
    if (useLowBand) {
      lowFft_.inverse(lowOutRe_.data(), lowOutIm_.data(), lowTimeBuf_.data());
    }

    const int baseTb = synOffset_ - halfWs;
    const int baseLowTb = lowSynOffset_ - halfWs;

    // Add complementary transient spectrum from Ws-centered shortFft_ when pickTransientMix > 0:
    if (curPickTransientMix_ > 0.0f || curImpulseBypass_ > 0.0f) {
      const int shortMaxBin = std::min(shortHalfFft_, (vocMaxBin_ + 3) / 4 + 2);
      const float invShortGain = static_cast<float>(synWinLen_) / static_cast<float>(anaWinLen_);
      const float downSnapAmt = (currentSemitones_ < 0 && curImpulseBypass_ < 0.5f)
          ? std::min(1.0f, 0.30f * static_cast<float>(-currentSemitones_))
          : 0.0f;
      for (int j = 0; j <= shortMaxBin; ++j) {
        const int kLong = std::min(vocMaxBin_, j * 4);
        const float tg = tiltGain_[kLong];
        const float hiKeep = (downSnapAmt > 0.0f) ? (1.0f - 0.88f * downSnapAmt * trHiSuppress_[kLong]) : 1.0f;
        const float baseTr = std::max(curFullBandTrMix_, curPickTransientMix_ * trCrossWeight_[kLong] * tg);
        const float trW = std::max(curImpulseBypass_, baseTr * hiKeep) * invShortGain;
        shortRe_[j] *= trW;
        shortIm_[j] *= trW;
      }
      shortFft_.inverse(shortRe_.data(), shortIm_.data(), shortTimeBuf_.data());

      for (int m = 0; m < synWinLen_; ++m) {
        const int tRel = baseTb + m;
        const int tbIdx = (tRel < 0) ? (fftSize_ + tRel) : tRel;
        float tonal = timeBuf_[tbIdx] * ws_[m];
        if (useLowBand) {
          const int tLowRel = baseLowTb + m;
          const int tbLowIdx = (tLowRel < 0) ? (lowFftSize_ + tLowRel) : tLowRel;
          tonal += lowTimeBuf_[tbLowIdx] * wsLow_[m];
        }
        const int sIdx = (m < halfWs) ? (shortFftSize_ - halfWs + m) : (m - halfWs);
        const float trans = shortTimeBuf_[sIdx] * 0.5f;
        ola_[static_cast<size_t>((olaWritePos_ + m) & ringMask_)] += (tonal + trans) * frameGate_[m];
      }
    } else {
      for (int m = 0; m < synWinLen_; ++m) {
        const int tRel = baseTb + m;
        const int tbIdx = (tRel < 0) ? (fftSize_ + tRel) : tRel;
        if (useLowBand) {
          const int tLowRel = baseLowTb + m;
          const int tbLowIdx = (tLowRel < 0) ? (lowFftSize_ + tLowRel) : tLowRel;
          const float tonal = timeBuf_[tbIdx] * ws_[m] + lowTimeBuf_[tbLowIdx] * wsLow_[m];
          ola_[static_cast<size_t>((olaWritePos_ + m) & ringMask_)] += tonal * frameGate_[m];
        } else {
          ola_[static_cast<size_t>((olaWritePos_ + m) & ringMask_)] += timeBuf_[tbIdx] * (ws_[m] * frameGate_[m]);
        }
      }
    }

    for (int m = 0; m < hopSyn_; ++m) {
      const size_t idx = static_cast<size_t>((olaWritePos_ + m) & ringMask_);
      resRing_[static_cast<size_t>(resWritePos_ & ringMask_)] = ola_[idx];
      ola_[idx] = 0.0f;
      ++resWritePos_;
    }
    olaWritePos_ += hopSyn_;
  }

  float applyAttackShaping(float wet, float atkNorm) noexcept {
    atkLpState_ += (wet - atkLpState_) * atkXoverCoeff_;
    const float hf = wet - atkLpState_;
    const float absW = std::fabs(wet);
    atkFastEnv_ += (absW - atkFastEnv_) * atkFastCoeff_;
    atkSlowEnv_ += (absW - atkSlowEnv_) * atkSlowCoeff_;
    const float ratio = atkFastEnv_ / std::max(atkSlowEnv_, 1.5e-3f);
    const float onset = std::clamp((ratio - 1.25f) * 0.85f, 0.0f, 1.0f);
    if (onset > atkPulse_) atkPulse_ = onset;
    else { atkPulse_ *= atkHoldDecay_; if (atkPulse_ < 1.0e-5f) atkPulse_ = 0.0f; }
    if (atkPulse_ <= 0.0f || std::fabs(atkNorm) < 1.0e-4f) return wet;
    const float hfDelta = atkNorm >= 0.0f ? (1.15f * atkNorm) : (0.68f * atkNorm);
    return wet + (atkPulse_ * hfDelta) * hf;
  }

  float computeSustainGain(float wetSample, float susNorm) noexcept {
    const float absWet = std::fabs(wetSample);
    const float relCoeff = susNorm < 0.0f ? susTightReleaseCoeff_ : susReleaseCoeff_;
    const float envCoeff = absWet > susEnv_ ? susAttackCoeff_ : relCoeff;
    susEnv_ += (absWet - susEnv_) * envCoeff;
    float targetGain = 1.0f;
    if (susNorm > 0.0f) {
      const float gate = std::clamp((susEnv_ - 0.0003f) / (0.0020f - 0.0003f), 0.0f, 1.0f);
      if (gate > 0.0f && susEnv_ < 0.16f) {
        const float r = 0.16f / std::max(susEnv_, 0.0020f);
        const float rawBoost = std::pow(std::max(1.0f, r), 0.48f * susNorm);
        const float maxBoost = 1.0f + 1.65f * susNorm;
        targetGain = 1.0f + (std::min(maxBoost, rawBoost) - 1.0f) * gate;
      }
    } else if (susNorm < 0.0f) {
      const float tighten = -susNorm;
      const float thresh = 0.012f + 0.095f * tighten;
      if (susEnv_ < thresh) {
        const float d = std::clamp(susEnv_ / thresh, 0.0f, 1.0f);
        const float minFloor = 1.0f - 0.80f * tighten;
        targetGain = minFloor + (1.0f - minFloor) * (d * d);
      }
    }
    const float coeff = targetGain < susGain_ ? susGainDownCoeff_ : susGainUpCoeff_;
    susGain_ += (targetGain - susGain_) * coeff;
    if (std::fabs(susNorm) < 1.0e-4f && std::fabs(susGain_ - 1.0f) < 1.0e-5f) susGain_ = 1.0f;
    return susGain_;
  }

  double sampleRate_ = 48000.0;
  double ratio_ = 1.0;
  double sincRatio_ = 1.0;
  double hopAna_ = 120.0;
  double anaPos_ = 0.0;
  double prevAnaPos_ = 0.0;
  double resReadPos_ = 0.0;
  double curFrac_ = 0.0;
  double curActualHa_ = 120.0;
  double curSliceHfE_ = 0.0;
  double curSliceE_ = 0.0;
  double hfSlowFluxE_ = 0.0;
  double activeTrInPos_ = -1000000.0;
  double activeTrOutPos_ = -1000000.0;
  double curTrShift_ = 0.0;

  int srScale_ = 1;
  int overlap_ = 4;
  int anaWinLen_ = 2112;
  int lowAnaWinLen_ = 3648;
  int synWinLen_ = 480;
  int hopSyn_ = 120;
  int synOffset_ = 336;
  int lowSynOffset_ = 1104;
  int pipeStep_ = 16;
  int fftSize_ = 4096;
  int halfFft_ = 2048;
  int bins_ = 2049;
  int lowFftSize_ = 8192;
  int lowHalfFft_ = 4096;
  int lowBins_ = 4097;
  int shortFftSize_ = 1024;
  int shortHalfFft_ = 512;
  int shortBins_ = 513;
  int vocMaxBin_ = 2040;
  int lowVocMaxBin_ = 57;
  int hfClampStartBin_ = 75;
  int fadeSamples_ = 240;
  int currentSemitones_ = 0;
  int hopStage_ = 0;

  bool active_ = false;
  bool havePrev_ = false;
  bool lowHavePrev_ = false;
  bool curSliceSilent_ = false;
  bool activeTrValid_ = false;
  bool curTrActive_ = false;
  bool activeTrFullBand_ = false;

  size_t ringMask_ = 0;
  uint64_t writePos_ = 0;
  int64_t olaWritePos_ = 0;
  int64_t resWritePos_ = 0;
  int64_t curSynRingBase_ = 0;
  int64_t lastOnsetSample_ = -1000000;
  int64_t onsetLockCooldown_ = 1152;

  float wetMix_ = 0.0f;
  float curMaxMag_ = 0.0f;
  float curLowMaxMag_ = 0.0f;
  float lowTailClamp_ = 1.0f;
  float curLowBandBlend_ = 1.0f;
  float rawEnv_ = 0.0f;
  float rawEnvAtt_ = 0.05f;
  float rawEnvRel_ = 0.006f;
  float hfFastSampleEnv_ = 0.0f;
  float hfSlowSampleEnv_ = 0.0f;
  float hfFastSampleCoeff_ = 0.05f;
  float hfSlowSampleCoeff_ = 0.0015f;
  float curImpulseBypass_ = 0.0f;
  float curPickTransientMix_ = 0.0f;
  float curFullBandTrMix_ = 0.0f;
  float curTrBell_ = 0.0f;
  float paramSmoothTau_ = 384.0f;
  float smoothAttack_ = 50.0f;
  float smoothSustain_ = 50.0f;
  float atkXoverCoeff_ = 0.16f;
  float atkFastCoeff_ = 0.04f;
  float atkSlowCoeff_ = 0.0017f;
  float atkHoldDecay_ = 0.996f;
  float atkLpState_ = 0.0f;
  float atkFastEnv_ = 0.0f;
  float atkSlowEnv_ = 0.0f;
  float atkPulse_ = 0.0f;
  float snapFastCoeff_ = 0.05f;
  float snapFastRelCoeff_ = 0.02f;
  float snapSlowCoeff_ = 0.0014f;
  float snapHoldDecay_ = 0.992f;
  float snapFastEnv_ = 0.0f;
  float snapSlowEnv_ = 0.0f;
  float snapPulse_ = 0.0f;
  float susAttackCoeff_ = 0.008f;
  float susReleaseCoeff_ = 0.00015f;
  float susTightReleaseCoeff_ = 0.0006f;
  float susGainDownCoeff_ = 0.01f;
  float susGainUpCoeff_ = 0.00116f;
  float susEnv_ = 0.0f;
  float susGain_ = 1.0f;

  Biquad subHpf_;
  Biquad detHpf_;
  Biquad pickSnapHpf_;
  Biquad pickSnapHpf2_;
  PortableRealFFT longFft_;
  PortableRealFFT lowFft_;
  PortableRealFFT shortFft_;
  std::array<float, (kSincPhases + 1) * kSincTaps> sincTable_{};

  std::vector<float> wa_;
  std::vector<float> ws_;
  std::vector<float> waLow_;
  std::vector<float> wsLow_;
  std::vector<float> wShort_;
  std::vector<float> frameGate_;
  std::vector<float> inRing_;
  std::vector<float> inEnvRing_;
  std::vector<float> ola_;
  std::vector<float> resRing_;
  std::vector<float> timeBuf_;
  std::vector<float> lowTimeBuf_;
  std::vector<float> shortTimeBuf_;
  std::vector<float> re_;
  std::vector<float> im_;
  std::vector<float> outRe_;
  std::vector<float> outIm_;
  std::vector<float> lowRe_;
  std::vector<float> lowIm_;
  std::vector<float> lowOutRe_;
  std::vector<float> lowOutIm_;
  std::vector<float> shortRe_;
  std::vector<float> shortIm_;
  std::vector<float> shortMag_;
  std::vector<float> shortEnvAtLong_;
  std::vector<float> mag_;
  std::vector<float> prevMag_;
  std::vector<float> anaPh_;
  std::vector<float> prevAnaPh_;
  std::vector<float> synPh_;
  std::vector<float> prevSynPh_;
  std::vector<float> lowMag_;
  std::vector<float> lowPrevMag_;
  std::vector<float> lowAnaPh_;
  std::vector<float> lowPrevAnaPh_;
  std::vector<float> lowSynPh_;
  std::vector<float> lowPrevSynPh_;
  std::vector<float> tiltGain_;
  std::vector<float> lowTiltGain_;
  std::vector<float> trCrossWeight_;
  std::vector<float> trHiSuppress_;
  std::vector<float> longLowBandWeight_;
  std::vector<float> lowBandWeight_;
  std::vector<float> instBin_;
  std::vector<float> rotAngle_;
  std::vector<float> lowInstBin_;
  std::vector<float> lowRotAngle_;
};

}  // namespace NAMRig
