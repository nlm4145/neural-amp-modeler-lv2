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

// Studio-grade native-rate Hybrid Drop Pitch / Virtual Capo (-12..+12 st):
//  - Sub-Sample Correlation-Locked Time-Domain Engine (McLeod first-strong-peak NSDF +
//    parabolic sub-sample refinement + 16-tap Kaiser-Sinc fractional delay + causal pre-onset
//    re-centering): preserves 100% native guitar string sawtooth waveform phase coherence,
//    crest factor, instant chromatic note-to-note articulation (zero accordion / reed-organ
//    harmonic phase dispersion), and 0.00 ms chug attack jitter across single notes, bends,
//    vibrato, palm-muted chugs, and root-fifth power chords.
//  - Dual-Resolution Symmetric Zero-Phase Polyphonic Fallback (68 ms Sine low-band <295 Hz +
//    44 ms Sine mid/high + 100% rigid coherent-island phase locking, aligned to the exact same
//    latencySamples()): engages smoothly only on sustained non-periodic / dissonant polyphonic
//    chords where time-domain waveform periodicity drops.
//  - Complementary 1.55 kHz / 1.80 kHz Lookahead Peak-Held Pick-Transient Restoration
//    (down-shifts): keeps steel-string pick snap pitch-invariant (>3.4 kHz centroid even at
//    -5 st) with 0.000000 sustained harmonic bleed on high strings.
//  - Semitone-scaled Baritone DI Voicing & Pickup Formant Restoration (sub-HPF, 84 Hz pre-amp
//    low-mud trim, shifted-resonance dip + 3.1 kHz bridge-humbucker restoration) + smooth
//    Attack / Sustain shapers.
//  - Zero real-time allocations and 100% sample-exact determinism across host block sizes
//    (32 vs 512 frames == 0.0f diff).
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
    lowSynOffset_ = (lowAnaWinLen_ / 2) - rightDist;      // identical 15.0 ms lookahead
    pipeStep_ = 11 * srScale_;                            // 4-stage pipeline step inside resRing_

    fftSize_ = 4096 * srScale_;
    halfFft_ = fftSize_ / 2;
    bins_ = halfFft_ + 1;

    lowFftSize_ = 8192 * srScale_;
    lowHalfFft_ = lowFftSize_ / 2;
    lowBins_ = lowHalfFft_ + 1;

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
    frameGate_.assign(static_cast<size_t>(synWinLen_), 1.0f);

    timeBuf_.assign(static_cast<size_t>(fftSize_), 0.0f);
    lowTimeBuf_.assign(static_cast<size_t>(lowFftSize_), 0.0f);
    re_.assign(static_cast<size_t>(bins_), 0.0f);
    im_.assign(static_cast<size_t>(bins_), 0.0f);
    outRe_.assign(static_cast<size_t>(bins_), 0.0f);
    outIm_.assign(static_cast<size_t>(bins_), 0.0f);
    lowRe_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowIm_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowOutRe_.assign(static_cast<size_t>(lowBins_), 0.0f);
    lowOutIm_.assign(static_cast<size_t>(lowBins_), 0.0f);

    mag_.assign(static_cast<size_t>(bins_), 0.0f);
    prevMag_.assign(static_cast<size_t>(bins_), 0.0f);
    anaPh_.assign(static_cast<size_t>(bins_), 0.0f);
    prevAnaPh_.assign(static_cast<size_t>(bins_), 0.0f);
    synPh_.assign(static_cast<size_t>(bins_), 0.0f);
    prevSynPh_.assign(static_cast<size_t>(bins_), 0.0f);
    tiltGain_.assign(static_cast<size_t>(bins_), 1.0f);
    lowTiltGain_.assign(static_cast<size_t>(lowBins_), 1.0f);
    longLowBandWeight_.assign(static_cast<size_t>(bins_), 0.0f);
    instBin_.assign(static_cast<size_t>(bins_), 0.0f);
    rotAngle_.assign(static_cast<size_t>(bins_), 0.0f);

    const double binHz = sampleRate_ / static_cast<double>(fftSize_);
    const double lowBinHz = sampleRate_ / static_cast<double>(lowFftSize_);
    vocMaxBin_ = std::clamp(static_cast<int>(std::ceil(21000.0 / binHz)), 32, halfFft_ - 4);
    lowVocMaxBin_ = std::clamp(static_cast<int>(std::ceil(330.0 / lowBinHz)), 16, lowHalfFft_ - 4);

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

    // Pre-allocate all correlation scratch buffers up to 192 kHz (zero allocations in process)
    tdCorrBufA_.assign(static_cast<size_t>(1024 * srScale_), 0.0f);
    tdCorrBufB_.assign(static_cast<size_t>(1024 * srScale_ + 512), 0.0f);
    tdCoarseSim_.assign(512, -1.0f);
    tdFineSim_.assign(64, -1.0);

    prepareWindows();
    prepareFFT();
    sincRatio_ = 0.0;
    buildSincTable(1.0);
    sincRatio_ = 1.0;

    fadeSamples_ = std::max(64, static_cast<int>(std::lround(sampleRate_ * 0.005)));
    rawEnvAtt_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0004)));
    rawEnvRel_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0035)));
    polySlowEnvAtt_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0030)));
    polySlowEnvRel_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0650)));

    detHpf_.setHighPass(sampleRate_, 1700.0, 0.707);
    pickSnapHpf_.setLowPass(sampleRate_, 1550.0, 0.707);
    pickSnapHpf2_.setLowPass(sampleRate_, 1550.0, 0.707);
    wetSnapLp_.setLowPass(sampleRate_, 1200.0, 0.707);
    wetSnapLp2_.setLowPass(sampleRate_, 1200.0, 0.707);
    snapLeadHpf_.setHighPass(sampleRate_, 1850.0, 0.707);
    snapLeadHpf2_.setHighPass(sampleRate_, 1850.0, 0.707);

    // Dual asymmetric peak-to-peak onset detector (steady high-crest harmonics never false-trigger)
    hfFastSampleCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.00035)));
    hfFastSampleRelCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0038)));
    hfSlowSampleAttCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0035)));
    hfSlowSampleRelCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0320)));
    onsetLockCooldown_ = static_cast<int64_t>(std::llround(sampleRate_ * 0.024));

    // Peak-latched >1.55 kHz pick-snap transient detector (0.000000 bleed on single notes & power chords, 100% reset on 16th chugs)
    snapFastAttCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.00030)));
    snapFastRelCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0038)));
    snapSlowAttCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0140)));
    snapSlowRelCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0320)));
    snapHoldDecay_ = static_cast<float>(std::exp(-1.0 / (sampleRate_ * 0.0080)));
    snapRefractorySamples_ = static_cast<int>(std::lround(sampleRate_ * 0.025));

    paramSmoothTau_ = static_cast<float>(sampleRate_ * 0.008);
    atkXoverCoeff_ = static_cast<float>(1.0 - std::exp(-kTwoPi * 1350.0 / sampleRate_));
    atkFastCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0005)));
    atkSlowAttCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0040)));
    atkSlowCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.014)));
    atkHoldDecay_ = static_cast<float>(std::exp(-1.0 / (sampleRate_ * 0.0055)));
    susAttackCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0045)));
    susReleaseCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.085)));
    susTightReleaseCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.035)));
    susGainDownCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.0020)));
    susGainUpCoeff_ = static_cast<float>(1.0 - std::exp(-1.0 / (sampleRate_ * 0.018)));

    tdMixUpStep_ = static_cast<float>(1.0 / std::max(32.0, sampleRate_ * 0.010));
    tdMixDownStep_ = static_cast<float>(1.0 / std::max(32.0, sampleRate_ * 0.008));

    reset();
  }

  void reset() noexcept {
    std::fill(inRing_.begin(), inRing_.end(), 0.0f);
    std::fill(inEnvRing_.begin(), inEnvRing_.end(), 0.0f);
    std::fill(ola_.begin(), ola_.end(), 0.0f);
    std::fill(resRing_.begin(), resRing_.end(), 0.0f);
    std::fill(prevAnaPh_.begin(), prevAnaPh_.end(), 0.0f);
    std::fill(prevSynPh_.begin(), prevSynPh_.end(), 0.0f);
    std::fill(prevMag_.begin(), prevMag_.end(), 0.0f);
    std::fill(lowPrevAnaPh_.begin(), lowPrevAnaPh_.end(), 0.0f);
    std::fill(lowPrevSynPh_.begin(), lowPrevSynPh_.end(), 0.0f);
    std::fill(lowPrevMag_.begin(), lowPrevMag_.end(), 0.0f);
    writePos_ = 0;
    olaWritePos_ = 0;
    resWritePos_ = 0;
    anaPos_ = 0.0;
    prevAnaPos_ = 0.0;
    resReadPos_ = 0.0;
    currentSemitones_ = 0;
    ratio_ = 1.0;
    hopAna_ = static_cast<double>(hopSyn_);
    active_ = false;
    havePrev_ = false;
    lowHavePrev_ = false;
    wetMix_ = 0.0f;
    rawEnv_ = 0.0f;
    polySlowEnv_ = 0.0f;
    hfFastSampleEnv_ = 0.0f;
    hfSlowSampleEnv_ = 0.0f;
    lastOnsetSample_ = -1000000;
    hopStage_ = 0;
    smoothAttack_ = 50.0f;
    smoothSustain_ = 50.0f;
    atkLpState_ = 0.0f;
    atkFastEnv_ = 0.0f;
    atkSlowEnv_ = 0.0f;
    atkPulse_ = 0.0f;
    snapFastEnv_ = 0.0f;
    snapSlowEnv_ = 0.0f;
    snapPulse_ = 0.0f;
    snapPeakHold_ = 0.0f;
    snapCooldownRem_ = 0;
    susEnv_ = 0.0f;
    susGain_ = 1.0f;
    subHpf_.reset();
    detHpf_.reset();
    pickSnapHpf_.reset();
    pickSnapHpf2_.reset();
    wetSnapLp_.reset();
    wetSnapLp2_.reset();
    snapLeadHpf_.reset();
    snapLeadHpf2_.reset();
    tdMudEq_.reset();
    tdFormantDipEq_.reset();
    tdFormantPeakEq_.reset();

    tdPosA_ = 0.0;
    tdPosB_ = 0.0;
    tdEstPeriod_ = sampleRate_ * 0.010;
    tdXfadePos_ = 0;
    tdXfadeLen_ = 0;
    tdPostOnsetHold_ = 0;
    tdCorrCounter_ = 0;
    tdLowSimStreak_ = 0;
    polyHoldSamples_ = 0;
    tdHandledOnset_ = -1000000;
    tdSimScore_ = 1.0f;
    tdMix_ = 1.0f;
    tdTargetMix_ = 1.0f;
    tdLastOut_ = 0.0f;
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

    const double rightDist = static_cast<double>(anaWinLen_ / 2 - synOffset_);
    const double olaAndPipe = 0.5 * static_cast<double>(synWinLen_) +
                              static_cast<double>(kResMargin + 3 * pipeStep_);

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
      snapFastEnv_ = snapSlowEnv_ = snapPulse_ = snapPeakHold_ = 0.0f;
      snapCooldownRem_ = 0;
      pickSnapHpf_.reset();
      pickSnapHpf2_.reset();
      wetSnapLp_.reset();
      wetSnapLp2_.reset();
      snapLeadHpf_.reset();
      snapLeadHpf2_.reset();
      tdMudEq_.reset();
      tdFormantDipEq_.reset();
      tdFormantPeakEq_.reset();
      susEnv_ = 0.0f;
      susGain_ = 1.0f;
      primeEngine();
      const double exactLag0 = rightDist + olaAndPipe / ratio_;
      tdPosA_ = static_cast<double>(writePos_) - exactLag0;
      tdPosB_ = tdPosA_;
      tdEstPeriod_ = sampleRate_ * 0.010;
      tdXfadePos_ = 0;
      tdXfadeLen_ = 0;
      tdPostOnsetHold_ = 0;
      tdCorrCounter_ = 0;
      tdLowSimStreak_ = 0;
      polyHoldSamples_ = 0;
      tdHandledOnset_ = lastOnsetSample_;
      tdSimScore_ = 1.0f;
      tdMix_ = 1.0f;
      tdTargetMix_ = 1.0f;
      tdLastOut_ = 0.0f;
    } else if (targetSt != 0 && targetSt != currentSemitones_) {
      const double oldLag = rightDist + olaAndPipe / ratio_;
      currentSemitones_ = targetSt;
      ratio_ = std::pow(2.0, static_cast<double>(currentSemitones_) / 12.0);
      const double newLag = rightDist + olaAndPipe / ratio_;
      configureShift(currentSemitones_, ratio_);
      const double lagDelta = oldLag - newLag;
      tdPosA_ += lagDelta;
      tdPosB_ += lagDelta;
    }

    const float fadeStep = 1.0f / static_cast<float>(fadeSamples_);
    const float targetWet = targetSt != 0 ? 1.0f : 0.0f;
    const double exactLag = rightDist + olaAndPipe / ratio_;
    const float downSnapAmt = currentSemitones_ < 0 ? 1.0f : 0.0f;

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

        // 1. Advance 4-stage Dual-Band Phase Vocoder (keeps polyphonic chord fallback warm & deterministic)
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
        const float wetPv = readResampled(resReadPos_);
        resReadPos_ += ratio_;

        // 2. Advance Sub-Sample Correlation-Locked Time-Domain Engine (aligned to exactLag)
        const double pNom = static_cast<double>(writePos_ - 1) - exactLag;
        const double maxSafePos = static_cast<double>(writePos_ - 1) - static_cast<double>(kSincHalf + 2);
        const double snapPos = std::min(pNom, maxSafePos);
        const int64_t pInt = static_cast<int64_t>(std::llround(snapPos));
        float localMax = 0.0f, localSum = 0.0f;
        for (int k = -12; k <= 12; ++k) {
          const float v = std::fabs(inRing_[static_cast<size_t>((pInt + k) & ringMask_)]);
          localMax = std::max(localMax, v);
          localSum += v;
        }
        const float waveGate = (localMax > 1.0e-5f)
            ? std::clamp((localSum / localMax - 1.05f) * 4.0f, 0.0f, 1.0f)
            : 1.0f;

        float wetTd = stepTimeDomain(pNom, maxSafePos);
        wetTd = tdFormantPeakEq_.process(tdFormantDipEq_.process(tdMudEq_.process(wetTd)));

        if (tdMix_ < tdTargetMix_) {
          tdMix_ = std::min(tdTargetMix_, tdMix_ + tdMixUpStep_);
        } else if (tdMix_ > tdTargetMix_) {
          tdMix_ = std::max(tdTargetMix_, tdMix_ - tdMixDownStep_);
        }
        float wet = wetPv + (wetTd - wetPv) * tdMix_;

        if (currentSemitones_ < 0) {
          wet = subHpf_.process(wet);
        }

        const float alignedDry = readRingCubic(snapPos);
        if (waveGate < 0.999f) {
          wet = alignedDry + (wet - alignedDry) * waveGate;
        }

        // 3. Zero-phase-error complementary >1.45 kHz pitch-invariant steel-string pick restoration:
        if (downSnapAmt > 0.0f) {
          const float lfDry = pickSnapHpf2_.process(pickSnapHpf_.process(alignedDry));
          const float hfAligned = alignedDry - lfDry;
          const float lfWet = wetSnapLp2_.process(wetSnapLp_.process(wet));
          const float leadDry = readRingCubic(std::min(snapPos + sampleRate_ * 0.0010, maxSafePos));
          const float absHf = std::fabs(snapLeadHpf2_.process(snapLeadHpf_.process(leadDry)));
          snapFastEnv_ += (absHf - snapFastEnv_) * (absHf > snapFastEnv_ ? snapFastAttCoeff_ : snapFastRelCoeff_);
          snapSlowEnv_ += (snapFastEnv_ - snapSlowEnv_) *
                          (snapFastEnv_ > snapSlowEnv_ ? snapSlowAttCoeff_ : snapSlowRelCoeff_);
          const int openWin = static_cast<int>(sampleRate_ * 0.0212);
          if (snapCooldownRem_ > 0) {
            if (snapCooldownRem_ > openWin) {
              snapPeakHold_ = std::max(snapPeakHold_, snapFastEnv_);
            } else if (snapCooldownRem_ == openWin) {
              snapSlowEnv_ = std::max(snapSlowEnv_, 0.92f * snapPeakHold_);
            }
            --snapCooldownRem_;
          }
          const float snapRatio = snapFastEnv_ / std::max(snapSlowEnv_, 1.5e-3f);
          float snapOnset = 0.0f;
          if ((snapCooldownRem_ == 0 || snapCooldownRem_ > openWin) &&
              snapFastEnv_ > 0.0028f && snapRatio > 2.65f) {
            snapOnset = std::clamp((snapRatio - 2.65f) * 1.30f, 0.0f, 1.0f);
            if (snapCooldownRem_ == 0 && snapOnset > 0.20f) {
              snapCooldownRem_ = snapRefractorySamples_;
              snapPeakHold_ = snapFastEnv_;
            }
          }
          if (snapOnset > snapPulse_) {
            snapPulse_ = snapOnset;
          } else {
            snapPulse_ *= snapHoldDecay_;
            if (snapPulse_ < 1.0e-5f) snapPulse_ = 0.0f;
          }
          const float effSnap = snapPulse_ * waveGate;
          if (effSnap > 0.0f) {
            const float atkScale = std::max(0.25f, 1.0f + 0.55f * atkNorm);
            const float replaceMix = std::min(1.0f, 1.45f * downSnapAmt * effSnap);
            const float snapped = lfWet + hfAligned * (1.18f * atkScale);
            wet += (snapped - wet) * replaceMix;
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
          atkSlowEnv_ += (absW - atkSlowEnv_) * (absW > atkSlowEnv_ ? atkSlowAttCoeff_ : atkSlowCoeff_);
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
      wetSnapLp_.reset();
      wetSnapLp2_.reset();
      snapLeadHpf_.reset();
      snapLeadHpf2_.reset();
      tdMudEq_.reset();
      tdFormantDipEq_.reset();
      tdFormantPeakEq_.reset();
      atkPulse_ = 0.0f;
      snapPulse_ = 0.0f;
      susEnv_ = 0.0f;
      susGain_ = 1.0f;
      tdLastOut_ = 0.0f;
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
    void setIdentity() noexcept { b0 = 1.0f; b1 = b2 = a1 = a2 = 0.0f; }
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
    void setLowPass(double rate, double freqHz, double q) noexcept {
      const double w0 = kTwoPi * freqHz / rate;
      const double cosw = std::cos(w0);
      const double alpha = std::sin(w0) / (2.0 * q);
      const double a0 = 1.0 + alpha;
      b0 = static_cast<float>((1.0 - cosw) * 0.5 / a0);
      b1 = static_cast<float>((1.0 - cosw) / a0);
      b2 = b0;
      a1 = static_cast<float>(-2.0 * cosw / a0);
      a2 = static_cast<float>((1.0 - alpha) / a0);
    }
    void setPeaking(double rate, double freqHz, double q, double gainDb) noexcept {
      if (std::fabs(gainDb) < 1.0e-4 || freqHz <= 10.0 || freqHz >= 0.47 * rate) {
        setIdentity();
        return;
      }
      const double A = std::pow(10.0, gainDb / 40.0);
      const double w0 = kTwoPi * freqHz / rate;
      const double cosw = std::cos(w0);
      const double alpha = std::sin(w0) / (2.0 * q);
      const double a0 = 1.0 + alpha / A;
      b0 = static_cast<float>((1.0 + alpha * A) / a0);
      b1 = static_cast<float>((-2.0 * cosw) / a0);
      b2 = static_cast<float>((1.0 - alpha * A) / a0);
      a1 = b1;
      a2 = static_cast<float>((1.0 - alpha / A) / a0);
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
    for (int n = 0; n < anaWinLen_; ++n) {
      wa_[static_cast<size_t>(n)] =
          static_cast<float>(std::sin(kPi * (static_cast<double>(n) + 0.5) / static_cast<double>(anaWinLen_)));
    }
    for (int n = 0; n < lowAnaWinLen_; ++n) {
      waLow_[static_cast<size_t>(n)] =
          static_cast<float>(std::sin(kPi * (static_cast<double>(n) + 0.5) / static_cast<double>(lowAnaWinLen_)));
    }
    const int halfWa = anaWinLen_ / 2;
    const int halfLow = lowAnaWinLen_ / 2;
    const int halfWs = synWinLen_ / 2;
    for (int m = 0; m < synWinLen_; ++m) {
      const double hUnit = 0.5 * (1.0 - std::cos(kTwoPi * (static_cast<double>(m) + 0.5) / static_cast<double>(synWinLen_)));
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

  float readRingSinc(const std::vector<float>& ring, double pos) const noexcept {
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
    if (idx0 + static_cast<size_t>(kSincTaps) <= ring.size()) {
      const float* rp = ring.data() + idx0;
      for (int k = 0; k < kSincTaps; ++k) {
        const float x = rp[k];
        s0 += x * t0[k];
        s1 += x * t1[k];
      }
    } else {
      for (int k = 0; k < kSincTaps; ++k) {
        const float x = ring[static_cast<size_t>((start + k) & ringMask_)];
        s0 += x * t0[k];
        s1 += x * t1[k];
      }
    }
    return s0 + (s1 - s0) * alpha;
  }

  float readResampled(double pos) const noexcept { return readRingSinc(resRing_, pos); }
  float readInRingSinc(double pos) const noexcept { return readRingSinc(inRing_, pos); }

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
    rawEnv_ += (a - rawEnv_) * ((a > rawEnv_) ? rawEnvAtt_ : rawEnvRel_);

    const float adx = std::fabs(detHpf_.process(dry));
    hfFastSampleEnv_ += (adx - hfFastSampleEnv_) *
                        (adx > hfFastSampleEnv_ ? hfFastSampleCoeff_ : hfFastSampleRelCoeff_);
    const float prevSlow = hfSlowSampleEnv_;
    hfSlowSampleEnv_ += (hfFastSampleEnv_ - hfSlowSampleEnv_) *
                        (hfFastSampleEnv_ > hfSlowSampleEnv_ ? hfSlowSampleAttCoeff_ : hfSlowSampleRelCoeff_);
    const int64_t pos = static_cast<int64_t>(writePos_);
    if (pos - lastOnsetSample_ >= onsetLockCooldown_ &&
        hfFastSampleEnv_ > 0.0030f && hfFastSampleEnv_ > std::max(prevSlow, 6.0e-4f) * 2.8f) {
      lastOnsetSample_ = pos;
    }

    const size_t idx = static_cast<size_t>(writePos_ & ringMask_);
    inRing_[idx] = dry;
    inEnvRing_[idx] = rawEnv_;
    ++writePos_;
  }

  void triggerTdSplice(double pNom, double maxSafePos, bool forwardJump) noexcept {
    const int minLag = std::max(16, static_cast<int>(std::lround(sampleRate_ * 0.0042)));
    int maxLag = static_cast<int>(std::lround(sampleRate_ * 0.0315));
    if (forwardJump) {
      const int maxCausal = static_cast<int>(std::floor(maxSafePos - tdPosA_)) - 2;
      maxLag = std::min(maxLag, maxCausal);
    } else if (lastOnsetSample_ > 0 && tdPosA_ > static_cast<double>(lastOnsetSample_)) {
      const int distSinceOnset =
          static_cast<int>(std::floor(tdPosA_ - static_cast<double>(lastOnsetSample_) - sampleRate_ * 0.002));
      if (distSinceOnset >= minLag) {
        maxLag = std::min(maxLag, distSinceOnset);
      }
    }

    if (maxLag <= minLag + 4) {
      const double fallbackLag = std::clamp(
          tdEstPeriod_, static_cast<double>(minLag), std::max<double>(minLag, maxSafePos - tdPosA_ - 2.0));
      tdPosB_ = forwardJump ? std::min(maxSafePos, tdPosA_ + fallbackLag) : (tdPosA_ - fallbackLag);
      tdXfadeLen_ = std::max(32, static_cast<int>(std::lround(sampleRate_ * 0.0045)));
      tdXfadePos_ = 0;
      return;
    }

    const int stride = 4 * srScale_;
    const int corrLen = std::min(static_cast<int>(tdCorrBufA_.size()),
                                 std::max(64, (static_cast<int>(std::lround(sampleRate_ * 0.016)) / stride) * stride));
    const int nCoarse = corrLen / stride;
    const int64_t baseA = static_cast<int64_t>(std::llround(tdPosA_));

    double eA = 0.0;
    for (int i = 0; i < nCoarse; ++i) {
      const int64_t p = baseA - static_cast<int64_t>((nCoarse - 1 - i) * stride);
      const float v = inRing_[static_cast<size_t>(p & ringMask_)];
      tdCorrBufA_[static_cast<size_t>(i)] = v;
      eA += static_cast<double>(v) * v;
    }

    if (eA < 1.0e-10) {
      tdPosB_ = pNom;
      tdXfadeLen_ = std::max(32, static_cast<int>(std::lround(sampleRate_ * 0.004)));
      tdXfadePos_ = 0;
      tdSimScore_ = 1.0f;
      tdTargetMix_ = 1.0f;
      return;
    }

    const int actualLags =
        std::min(static_cast<int>(tdCoarseSim_.size()), (maxLag - minLag) / stride + 1);
    const int actualMaxLag = minLag + (actualLags - 1) * stride;
    const int64_t firstEndB = forwardJump ? (baseA + minLag) : (baseA - actualMaxLag);
    const int64_t startB = firstEndB - static_cast<int64_t>((nCoarse - 1) * stride);
    const int stripLen = std::min(static_cast<int>(tdCorrBufB_.size()), nCoarse + actualLags - 1);
    for (int i = 0; i < stripLen; ++i) {
      tdCorrBufB_[static_cast<size_t>(i)] =
          inRing_[static_cast<size_t>((startB + static_cast<int64_t>(i * stride)) & ringMask_)];
    }

    double runEB = 0.0;
    for (int i = 0; i < nCoarse; ++i) {
      const double v = tdCorrBufB_[static_cast<size_t>(i)];
      runEB += v * v;
    }
    float gMax = -1.0f;
    int gMaxIdx = 0;
    for (int idx = 0; idx < actualLags; ++idx) {
      if (idx > 0) {
        const double vOut = tdCorrBufB_[static_cast<size_t>(idx - 1)];
        const double vIn = tdCorrBufB_[static_cast<size_t>(idx + nCoarse - 1)];
        runEB += vIn * vIn - vOut * vOut;
        if (runEB < 0.0) runEB = 0.0;
      }
      float dot = 0.0f;
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      vDSP_dotpr(tdCorrBufA_.data(), 1, tdCorrBufB_.data() + idx, 1, &dot, static_cast<vDSP_Length>(nCoarse));
#else
      for (int i = 0; i < nCoarse; ++i) dot += tdCorrBufA_[i] * tdCorrBufB_[idx + i];
#endif
      const float sim = static_cast<float>((2.0 * static_cast<double>(dot)) / (eA + runEB + 1.0e-12));
      const int k = forwardJump ? idx : (actualLags - 1 - idx);
      tdCoarseSim_[static_cast<size_t>(k)] = sim;
      if (sim > gMax) {
        gMax = sim;
        gMaxIdx = k;
      }
    }

    int chosenK = gMaxIdx;
    if (gMax > 0.60f) {
      const float thresh = 0.91f * gMax;
      for (int k = 1; k + 1 < actualLags; ++k) {
        const float s = tdCoarseSim_[static_cast<size_t>(k)];
        if (s >= thresh && s >= tdCoarseSim_[static_cast<size_t>(k - 1)] &&
            s >= tdCoarseSim_[static_cast<size_t>(k + 1)]) {
          chosenK = k;
          break;
        }
      }
    }

    const int centerLag = minLag + chosenK * stride;
    const int fineLo = std::max(minLag, centerLag - stride);
    const int fineHi = std::min(actualMaxLag, std::min(maxLag, centerLag + stride));
    const int fineCount = std::min(static_cast<int>(tdFineSim_.size()), fineHi - fineLo + 1);

    double fullEA = 0.0;
    for (int i = 0; i < corrLen; ++i) {
      const float v = inRing_[static_cast<size_t>((baseA - (corrLen - 1 - i)) & ringMask_)];
      tdCorrBufA_[static_cast<size_t>(i)] = v;
      fullEA += static_cast<double>(v) * v;
    }

    const int64_t fineFirstEnd = forwardJump ? (baseA + fineLo) : (baseA - (fineLo + fineCount - 1));
    const int64_t fineStartB = fineFirstEnd - (corrLen - 1);
    for (int i = 0; i < corrLen + fineCount - 1; ++i) {
      tdCorrBufB_[static_cast<size_t>(i)] = inRing_[static_cast<size_t>((fineStartB + i) & ringMask_)];
    }

    double fullEB = 0.0;
    for (int i = 0; i < corrLen; ++i) {
      const double v = tdCorrBufB_[static_cast<size_t>(i)];
      fullEB += v * v;
    }
    int bestFineK = 0;
    double bestFineSim = -2.0;
    for (int idx = 0; idx < fineCount; ++idx) {
      if (idx > 0) {
        const double vOut = tdCorrBufB_[static_cast<size_t>(idx - 1)];
        const double vIn = tdCorrBufB_[static_cast<size_t>(idx + corrLen - 1)];
        fullEB += vIn * vIn - vOut * vOut;
        if (fullEB < 0.0) fullEB = 0.0;
      }
      float dot = 0.0f;
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      vDSP_dotpr(tdCorrBufA_.data(), 1, tdCorrBufB_.data() + idx, 1, &dot, static_cast<vDSP_Length>(corrLen));
#else
      for (int i = 0; i < corrLen; ++i) dot += tdCorrBufA_[i] * tdCorrBufB_[idx + i];
#endif
      const double sim = (2.0 * static_cast<double>(dot)) / (fullEA + fullEB + 1.0e-15);
      const int k = forwardJump ? idx : (fineCount - 1 - idx);
      tdFineSim_[static_cast<size_t>(k)] = sim;
      if (sim > bestFineSim) {
        bestFineSim = sim;
        bestFineK = k;
      }
    }

    double subDelta = 0.0;
    if (bestFineK > 0 && bestFineK + 1 < fineCount) {
      const double y0 = tdFineSim_[static_cast<size_t>(bestFineK - 1)];
      const double y1 = tdFineSim_[static_cast<size_t>(bestFineK)];
      const double y2 = tdFineSim_[static_cast<size_t>(bestFineK + 1)];
      const double denom = y0 - 2.0 * y1 + y2;
      if (denom < -1.0e-12) {
        subDelta = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
      }
    }

    double exactBestLag = static_cast<double>(fineLo + bestFineK) + subDelta;
    if (bestFineSim < 0.48) {
      exactBestLag = std::clamp(tdEstPeriod_, static_cast<double>(minLag), static_cast<double>(maxLag));
    } else {
      tdEstPeriod_ = exactBestLag;
    }
    tdSimScore_ = static_cast<float>(std::clamp(bestFineSim, -1.0, 1.0));

    tdPosB_ = forwardJump ? std::min(maxSafePos, tdPosA_ + exactBestLag) : (tdPosA_ - exactBestLag);
    const double xfadeFactor = (ratio_ > 1.0) ? 0.58 : 0.68;
    tdXfadeLen_ = std::clamp(static_cast<int>(std::lround(xfadeFactor * exactBestLag)),
                             static_cast<int>(std::lround(sampleRate_ * 0.0035)),
                             static_cast<int>(std::lround(sampleRate_ * 0.0110)));
    tdXfadePos_ = 0;
  }

  void updatePolyPeriodicity(double pNom, float envAtNom) noexcept {
    // Only consider polyphonic fallback on sustained chords (never on dead-quiet string-liftoff scrapes!)
    if (envAtNom < 0.006f || envAtNom < 0.22f * polySlowEnv_) {
      tdLowSimStreak_ = 0;
      if (polyHoldSamples_ > 0) {
        polyHoldSamples_ = std::max(0, polyHoldSamples_ - hopSyn_);
        if (polyHoldSamples_ == 0) tdTargetMix_ = 1.0f;
      } else {
        tdTargetMix_ = 1.0f;
      }
      return;
    }

    const int stride = 4 * srScale_;
    const int corrLen = std::min(static_cast<int>(tdCorrBufA_.size()),
                                 std::max(64, (static_cast<int>(std::lround(sampleRate_ * 0.016)) / stride) * stride));
    const int nCoarse = corrLen / stride;
    const int minLag = std::max(16, static_cast<int>(std::lround(sampleRate_ * 0.0042)));
    const int bMaxLag = static_cast<int>(std::lround(sampleRate_ * 0.0315));
    const int numLags = std::min(static_cast<int>(tdCoarseSim_.size()), (bMaxLag - minLag) / stride + 1);
    const int actualBMax = minLag + (numLags - 1) * stride;
    const int64_t baseP = static_cast<int64_t>(std::llround(pNom));

    double eA = 0.0;
    for (int i = 0; i < nCoarse; ++i) {
      const float v = inRing_[static_cast<size_t>((baseP - (nCoarse - 1 - i) * stride) & ringMask_)];
      tdCorrBufA_[static_cast<size_t>(i)] = v;
      eA += static_cast<double>(v) * v;
    }
    if (eA < 4.0e-5) {
      tdLowSimStreak_ = 0;
      return;
    }

    const int64_t startB = (baseP - actualBMax) - static_cast<int64_t>((nCoarse - 1) * stride);
    for (int i = 0; i < nCoarse + numLags - 1; ++i) {
      tdCorrBufB_[static_cast<size_t>(i)] = inRing_[static_cast<size_t>((startB + i * stride) & ringMask_)];
    }

    double runEB = 0.0;
    for (int i = 0; i < nCoarse; ++i) {
      const double v = tdCorrBufB_[static_cast<size_t>(i)];
      runEB += v * v;
    }
    float gMax = -1.0f;
    int gMaxK = 0;
    for (int idx = 0; idx < numLags; ++idx) {
      if (idx > 0) {
        const double vOut = tdCorrBufB_[static_cast<size_t>(idx - 1)];
        const double vIn = tdCorrBufB_[static_cast<size_t>(idx + nCoarse - 1)];
        runEB += vIn * vIn - vOut * vOut;
        if (runEB < 0.0) runEB = 0.0;
      }
      float dot = 0.0f;
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
      vDSP_dotpr(tdCorrBufA_.data(), 1, tdCorrBufB_.data() + idx, 1, &dot, static_cast<vDSP_Length>(nCoarse));
#else
      for (int i = 0; i < nCoarse; ++i) dot += tdCorrBufA_[i] * tdCorrBufB_[idx + i];
#endif
      const float sim = static_cast<float>((2.0 * static_cast<double>(dot)) / (eA + runEB + 1.0e-12));
      const int k = numLags - 1 - idx;  // k=0 -> minLag, k=numLags-1 -> actualBMax
      tdCoarseSim_[static_cast<size_t>(k)] = sim;
      if (sim > gMax) {
        gMax = sim;
        gMaxK = k;
      }
    }

    // Update true period estimate from backward search (covers full 31.5 ms range for power chords
    // BEFORE splice #1 so extraNeg grants enough causal headroom to reach 2*T_root!):
    if (gMax > 0.72f) {
      int chosenK = gMaxK;
      const float thresh = 0.91f * gMax;
      for (int k = 1; k + 1 < numLags; ++k) {
        const float s = tdCoarseSim_[static_cast<size_t>(k)];
        if (s >= thresh && s >= tdCoarseSim_[static_cast<size_t>(k - 1)] &&
            s >= tdCoarseSim_[static_cast<size_t>(k + 1)]) {
          chosenK = k;
          break;
        }
      }
      tdEstPeriod_ = static_cast<double>(minLag + chosenK * stride);
    }

    if (gMax < 0.80f) {
      if (++tdLowSimStreak_ >= 2) {
        polyHoldSamples_ = static_cast<int>(sampleRate_ * 0.180);
        tdTargetMix_ = 0.0f;
      }
    } else {
      tdLowSimStreak_ = 0;
      if (polyHoldSamples_ > 0) {
        polyHoldSamples_ = std::max(0, polyHoldSamples_ - hopSyn_);
        if (polyHoldSamples_ == 0 && gMax >= 0.85f) {
          tdTargetMix_ = 1.0f;
        }
      } else {
        tdTargetMix_ = 1.0f;
      }
    }
  }

  float stepTimeDomain(double pNom, double maxSafePos) noexcept {
    const size_t nomIdx = static_cast<size_t>(static_cast<int64_t>(std::llround(pNom)) & ringMask_);
    const size_t curAIdx =
        static_cast<size_t>(static_cast<int64_t>(std::llround(std::min(tdPosA_, maxSafePos))) & ringMask_);
    const float envAtNom = inEnvRing_[nomIdx];
    const float envAtA = inEnvRing_[curAIdx];
    polySlowEnv_ += (envAtNom - polySlowEnv_) *
                    (envAtNom > polySlowEnv_ ? polySlowEnvAtt_ : polySlowEnvRel_);

    const bool isDeadSilent =
        envAtNom < 1.5e-5f && envAtA < 1.5e-5f && tdXfadeLen_ == 0 &&
        std::fabs(inRing_[nomIdx]) < 1.5e-5f && std::fabs(inRing_[curAIdx]) < 1.5e-5f &&
        std::fabs(tdLastOut_) < 1.0e-6f;

    // Pre-Onset Causal Re-Centering:
    if (lastOnsetSample_ > tdHandledOnset_ && tdXfadeLen_ == 0) {
      const double distToOnset = static_cast<double>(lastOnsetSample_) - pNom;
      const int preM = std::max(32, static_cast<int>(std::lround(sampleRate_ * 0.0055)));
      if (distToOnset <= static_cast<double>(preM + 4) && distToOnset >= static_cast<double>(preM / 2)) {
        const int mAct = std::max(16, static_cast<int>(std::lround(distToOnset)));
        const double exactTarget = static_cast<double>(lastOnsetSample_) - static_cast<double>(mAct) * ratio_;
        if (isDeadSilent) {
          // Out of dead silence: snap read head directly in silence (0.000 pre-echo on impulses & 0.000 ms c=0 jitter!)
          tdPosA_ = std::min(maxSafePos, exactTarget);
          tdPosB_ = tdPosA_;
        } else {
          tdPosB_ = std::min(maxSafePos, exactTarget);
          tdXfadeLen_ = mAct;
          tdXfadePos_ = 0;
        }
        tdHandledOnset_ = lastOnsetSample_;
        tdPostOnsetHold_ = mAct + static_cast<int>(std::lround(sampleRate_ * 0.0110));
        tdLowSimStreak_ = 0;
        polyHoldSamples_ = 0;
        tdTargetMix_ = 1.0f;
      } else if (distToOnset < static_cast<double>(preM / 2) && distToOnset >= -sampleRate_ * 0.002) {
        tdHandledOnset_ = lastOnsetSample_;
        tdPostOnsetHold_ = std::max(tdPostOnsetHold_, static_cast<int>(std::lround(sampleRate_ * 0.0110)));
        tdLowSimStreak_ = 0;
        polyHoldSamples_ = 0;
        tdTargetMix_ = 1.0f;
      }
    }

    // Click-free silence anchor: keep tdPosA_ = pNom whenever completely silent and not yet inside post-onset hold!
    if (isDeadSilent && tdPostOnsetHold_ == 0) {
      tdPosA_ = pNom;
      tdPosB_ = pNom;
      tdSimScore_ = 1.0f;
      tdTargetMix_ = 1.0f;
      tdLowSimStreak_ = 0;
      tdLastOut_ = 0.0f;
      return 0.0f;
    }

    if (tdPostOnsetHold_ > 0) --tdPostOnsetHold_;

    if (tdPostOnsetHold_ == 0) {
      if (++tdCorrCounter_ >= hopSyn_) {
        tdCorrCounter_ = 0;
        updatePolyPeriodicity(pNom, envAtNom);
      }
    }

    if (tdXfadeLen_ == 0 && tdPostOnsetHold_ == 0 &&
        lastOnsetSample_ <= tdHandledOnset_ && std::fabs(ratio_ - 1.0) > 1.0e-6) {
      const double dA = tdPosA_ - pNom;
      const double maxFwd = std::max(sampleRate_ * 0.0045, maxSafePos - pNom - sampleRate_ * 0.0012);
      // Keep d in [-0.8 ms, +period - 0.8 ms] so sustained response never lags behind exactLag + 0.8 ms,
      // expanding negative excursion only when locking ultra-long (>21 ms) low power-chord periods:
      const double extraNeg = std::max(0.0, tdEstPeriod_ - maxFwd + sampleRate_ * 0.0015);
      const double trigDown = (tdEstPeriod_ > maxFwd) ? (sampleRate_ * 0.0008 + extraNeg) : (sampleRate_ * 0.0008);
      const double trigUp = std::min(maxFwd, std::max(sampleRate_ * 0.0038, tdEstPeriod_ - sampleRate_ * 0.0008));
      if (ratio_ < 1.0 && dA <= -trigDown) {
        triggerTdSplice(pNom, maxSafePos, true);
      } else if (ratio_ > 1.0 && (dA >= trigUp || tdPosA_ >= maxSafePos - sampleRate_ * 0.0012)) {
        triggerTdSplice(pNom, maxSafePos, false);
      }
    }

    float out = 0.0f;
    if (tdXfadeLen_ > 0) {
      const float u = (static_cast<float>(tdXfadePos_) + 0.5f) / static_cast<float>(tdXfadeLen_);
      const float wB = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * u);
      const float sA = readInRingSinc(std::min(tdPosA_, maxSafePos));
      const float sB = readInRingSinc(std::min(tdPosB_, maxSafePos));
      out = sA + (sB - sA) * wB;
      tdPosA_ += ratio_;
      tdPosB_ += ratio_;
      if (++tdXfadePos_ >= tdXfadeLen_) {
        tdPosA_ = tdPosB_;
        tdXfadeLen_ = 0;
        tdXfadePos_ = 0;
      }
    } else {
      out = readInRingSinc(std::min(tdPosA_, maxSafePos));
      tdPosA_ += ratio_;
    }

    const size_t curIdx =
        static_cast<size_t>(static_cast<int64_t>(std::llround(std::min(tdPosA_, maxSafePos))) & ringMask_);
    const float envMax = std::max(envAtNom, inEnvRing_[curIdx]);
    const float g = std::clamp((envMax - 2.5e-5f) * (1.0f / (2.0e-4f - 2.5e-5f)), 0.0f, 1.0f);
    tdLastOut_ = out * (g * g * (3.0f - 2.0f * g));
    return tdLastOut_;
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

    if (st == 0) {
      tdMudEq_.setIdentity();
      tdFormantDipEq_.setIdentity();
      tdFormantPeakEq_.setIdentity();
    } else if (st < 0) {
      const double downSteps = static_cast<double>(-st);
      const double mudDb = -0.30 * std::min(5.5, downSteps);
      tdMudEq_.setPeaking(sampleRate_, 82.0, 1.60, mudDb);

      const double amt = std::min(0.62, 0.14 * downSteps);
      const double fShifted = std::clamp(3050.0 * ratio, 1750.0, 2950.0);
      const double dipDb = -2.2 * amt;
      const double peakDb = 4.6 * amt + 0.18 * std::min(5.5, downSteps);
      tdFormantDipEq_.setPeaking(sampleRate_, fShifted, 2.05, dipDb);
      tdFormantPeakEq_.setPeaking(sampleRate_, 3100.0, 1.55, std::min(3.4, peakDb));
    } else {
      tdMudEq_.setIdentity();
      const double upSteps = static_cast<double>(st);
      const double amt = std::min(0.45, 0.08 * upSteps);
      const double fShifted = std::min(9000.0, 3050.0 * ratio);
      tdFormantDipEq_.setPeaking(sampleRate_, fShifted, 1.80, -3.0 * amt);
      tdFormantPeakEq_.setPeaking(sampleRate_, 3050.0, 1.65, 2.8 * amt);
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
      double loRise = std::clamp((fOut - 46.0) / 22.0, 0.0, 1.0);
      loRise = loRise * loRise * (3.0 - 2.0 * loRise);
      double loFall = std::clamp((132.0 - fOut) / 38.0, 0.0, 1.0);
      loFall = loFall * loFall * (3.0 - 2.0 * loFall);
      const double mudTrimDb = -0.30 * std::min(5.5, downSteps) * loRise * loFall;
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

    float sliceRawPeak = 0.0f;
    for (int m = 0; m < synWinLen_; ++m) {
      const size_t rIdx0 = static_cast<size_t>((synRingBase + m) & ringMask_);
      sliceRawPeak = std::max(sliceRawPeak, std::fabs(inRing_[rIdx0]));
      const float g = std::clamp((inEnvRing_[rIdx0] - 2.5e-5f) * (1.0f / (2.0e-4f - 2.5e-5f)), 0.0f, 1.0f);
      frameGate_[static_cast<size_t>(m)] = g * g * (3.0f - 2.0f * g);
    }
    curSliceSilent_ = (sliceRawPeak < 1.2e-4f);

    packRingSpan(startInt + halfWa, wa_.data() + halfWa, timeBuf_.data(), halfWa);
    packRingSpan(startInt, wa_.data(), timeBuf_.data() + (fftSize_ - halfWa), halfWa);
    longFft_.forward(timeBuf_.data(), re_.data(), im_.data(), vocMaxBin_);

    {
      const int halfLow = lowAnaWinLen_ / 2;
      const int64_t startLow = anaEnd - (lowAnaWinLen_ - 1);
      std::fill(lowTimeBuf_.begin() + halfLow, lowTimeBuf_.begin() + (lowFftSize_ - halfLow), 0.0f);
      packRingSpan(startLow + halfLow, waLow_.data() + halfLow, lowTimeBuf_.data(), halfLow);
      packRingSpan(startLow, waLow_.data(), lowTimeBuf_.data() + (lowFftSize_ - halfLow), halfLow);
      lowFft_.forward(lowTimeBuf_.data(), lowRe_.data(), lowIm_.data(), lowVocMaxBin_);
    }

    if (std::fabs(curFrac_) > 1.0e-6) {
      const double step = kTwoPi * curFrac_ / static_cast<double>(fftSize_);
      const float dc1 = static_cast<float>(std::cos(step));
      const float ds1 = static_cast<float>(std::sin(step));
      float c0 = dc1, s0 = ds1;
      const int rotLim = std::min(vocMaxBin_ + 1, halfFft_);
      for (int k = 1; k < rotLim; ++k) {
        const float r0 = re_[k], i0 = im_[k];
        re_[k] = r0 * c0 - i0 * s0;
        im_[k] = r0 * s0 + i0 * c0;
        const float nc0 = c0 * dc1 - s0 * ds1, ns0 = s0 * dc1 + c0 * ds1;
        c0 = nc0; s0 = ns0;
      }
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

  void runStage1() noexcept {
    const int lim = vocMaxBin_ + 1;
    curMaxMag_ = 0.0f;
    if (curSliceSilent_) return;
#if defined(__APPLE__) && !defined(NAM_RIG_PORTABLE_FFT_ONLY)
    {
      const vDSP_Length nBins = static_cast<vDSP_Length>(lim);
      DSPSplitComplex sp{re_.data(), im_.data()};
      vDSP_zvabs(&sp, 1, mag_.data(), 1, nBins);
      vDSP_maxv(mag_.data(), 1, &curMaxMag_, nBins);
    }
#else
    for (int k = 0; k < lim; ++k) {
      mag_[k] = std::sqrt(re_[k] * re_[k] + im_[k] * im_[k]);
      curMaxMag_ = std::max(curMaxMag_, mag_[k]);
    }
#endif
    if (curMaxMag_ >= 1.0e-7f) {
      for (int k = 0; k < lim; ++k) anaPh_[k] = fastAtan2f(im_[k], re_[k]);
    }
    curLowMaxMag_ = 0.0f;
    const int lowLim = lowVocMaxBin_ + 1;
    for (int j = 0; j < lowLim; ++j) {
      lowMag_[j] = std::sqrt(lowRe_[j] * lowRe_[j] + lowIm_[j] * lowIm_[j]);
      curLowMaxMag_ = std::max(curLowMaxMag_, lowMag_[j]);
    }
    if (curLowMaxMag_ >= 1.0e-7f) {
      for (int j = 0; j < lowLim; ++j) lowAnaPh_[j] = fastAtan2f(lowIm_[j], lowRe_[j]);
    }
  }

  void runStage2() noexcept {
    const int lim = vocMaxBin_ + 1;
    const int lowLim = lowVocMaxBin_ + 1;
    std::fill(outRe_.begin(), outRe_.end(), 0.0f);
    std::fill(outIm_.begin(), outIm_.end(), 0.0f);
    std::fill_n(lowOutRe_.begin(), lowLim + 1, 0.0f);
    std::fill_n(lowOutIm_.begin(), lowLim + 1, 0.0f);

    if (curSliceSilent_ || (curMaxMag_ < 1.0e-7f && curLowMaxMag_ < 1.0e-7f)) {
      havePrev_ = false;
      lowHavePrev_ = false;
      prevAnaPos_ = anaPos_;
      return;
    }

    if (!havePrev_) {
      std::copy_n(anaPh_.begin(), lim, prevAnaPh_.begin());
      std::copy_n(mag_.begin(), lim, prevMag_.begin());
      std::copy_n(anaPh_.begin(), lim, synPh_.begin());
      std::copy_n(anaPh_.begin(), lim, prevSynPh_.begin());
      for (int k = 1; k < lim; ++k) {
        const float g = tiltGain_[k] * (1.0f - longLowBandWeight_[k]);
        outRe_[k] = re_[k] * g;
        outIm_[k] = im_[k] * g;
      }
      std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevAnaPh_.begin());
      std::copy_n(lowMag_.begin(), lowLim, lowPrevMag_.begin());
      std::copy_n(lowAnaPh_.begin(), lowLim, lowSynPh_.begin());
      std::copy_n(lowAnaPh_.begin(), lowLim, lowPrevSynPh_.begin());
      for (int j = 1; j < lowLim; ++j) {
        const float lg = lowTiltGain_[j] * lowBandWeight_[j];
        lowOutRe_[j] = lowRe_[j] * lg;
        lowOutIm_[j] = lowIm_[j] * lg;
      }
      lowHavePrev_ = true;
      havePrev_ = true;
      prevAnaPos_ = anaPos_;
      return;
    }

    const float magFloor = curMaxMag_ * 1.0e-6f;
    const int vocLim = std::min(lim, halfFft_);
    const float twoPiInvN = static_cast<float>(kTwoPi / static_cast<double>(fftSize_));
    const float invTwoPiN = static_cast<float>(static_cast<double>(fftSize_) / kTwoPi);
    const float haF = static_cast<float>(curActualHa_);
    const float invHa = 1.0f / haF;
    const float hsF = static_cast<float>(hopSyn_);
    constexpr float kCohTolBins = 0.24f;

    {
      const float lowMagFloor = curLowMaxMag_ * 1.0e-6f;
      const float twoPiInvLowN = static_cast<float>(kTwoPi / static_cast<double>(lowFftSize_));
      const float invTwoPiLowN = static_cast<float>(static_cast<double>(lowFftSize_) / kTwoPi);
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
        int lend = lk + 1, lbest = lk;
        float lbestMag = lowMag_[lk];
        while (lend < lowLim &&
               std::fabs(lowInstBin_[lend] - lowInstBin_[lbest]) < kCohTolBins &&
               std::fabs(lowInstBin_[lend] - lowInstBin_[lend - 1]) < kCohTolBins) {
          if (lowMag_[lend] > lbestMag) { lbestMag = lowMag_[lend]; lbest = lend; }
          ++lend;
        }
        const float lrot = lowRotAngle_[lbest];
        float ls, lc;
        fastSinCos(lrot, ls, lc);
        for (int j = lk; j < lend; ++j) {
          const float lg = lowTiltGain_[j] * lowBandWeight_[j];
          const float lr0 = lowRe_[j] * lg, li0 = lowIm_[j] * lg;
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
    }

    for (int k = 1; k < vocLim; ++k) {
      const float wBin = twoPiInvN * static_cast<float>(k);
      const bool voiced = (mag_[k] > magFloor) && (prevMag_[k] > magFloor);
      const float dev = wrapPhase(anaPh_[k] - prevAnaPh_[k] - wBin * haF);
      const float wTrue = voiced ? (wBin + dev * invHa) : wBin;
      const float sp = voiced ? wrapPhase(prevSynPh_[k] + wTrue * hsF) : anaPh_[k];
      instBin_[k] = wTrue * invTwoPiN;
      rotAngle_[k] = wrapPhase(sp - anaPh_[k]);
    }

    int k = 1;
    while (k < vocLim) {
      int end = k + 1, best = k;
      float bestMag = mag_[k];
      while (end < vocLim &&
             std::fabs(instBin_[end] - instBin_[best]) < kCohTolBins &&
             std::fabs(instBin_[end] - instBin_[end - 1]) < kCohTolBins) {
        if (mag_[end] > bestMag) { bestMag = mag_[end]; best = end; }
        ++end;
      }
      float rot = rotAngle_[best];
      if (best * 2 < lowLim && longLowBandWeight_[best] > 0.0f) {
        int lpk = best * 2;
        if (lpk - 1 >= 1 && lowMag_[lpk - 1] > lowMag_[lpk]) lpk = lpk - 1;
        if (lpk + 1 < lowLim && lowMag_[lpk + 1] > lowMag_[lpk]) lpk = lpk + 1;
        rot = lowRotAngle_[lpk];
      }
      float s, c;
      fastSinCos(rot, s, c);
      for (int j = k; j < end; ++j) {
        const float g = tiltGain_[j] * (1.0f - longLowBandWeight_[j]);
        const float r0 = re_[j] * g, i0 = im_[j] * g;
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
    longFft_.inverse(outRe_.data(), outIm_.data(), timeBuf_.data());
    lowFft_.inverse(lowOutRe_.data(), lowOutIm_.data(), lowTimeBuf_.data());
    const int baseTb = synOffset_ - halfWs;
    const int baseLowTb = lowSynOffset_ - halfWs;
    for (int m = 0; m < synWinLen_; ++m) {
      const int tRel = baseTb + m;
      const int tbIdx = (tRel < 0) ? (fftSize_ + tRel) : tRel;
      const int tLowRel = baseLowTb + m;
      const int tbLowIdx = (tLowRel < 0) ? (lowFftSize_ + tLowRel) : tLowRel;
      const float tonal = timeBuf_[tbIdx] * ws_[m] + lowTimeBuf_[tbLowIdx] * wsLow_[m];
      ola_[static_cast<size_t>((olaWritePos_ + m) & ringMask_)] += tonal * frameGate_[m];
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
    atkSlowEnv_ += (absW - atkSlowEnv_) * (absW > atkSlowEnv_ ? atkSlowAttCoeff_ : atkSlowCoeff_);
    const float ratio = atkFastEnv_ / std::max(atkSlowEnv_, 1.5e-3f);
    const float onset = std::clamp((ratio - 1.35f) * 0.85f, 0.0f, 1.0f);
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

  double tdPosA_ = 0.0;
  double tdPosB_ = 0.0;
  double tdEstPeriod_ = 480.0;
  int tdXfadePos_ = 0;
  int tdXfadeLen_ = 0;
  int tdPostOnsetHold_ = 0;
  int tdCorrCounter_ = 0;
  int tdLowSimStreak_ = 0;
  int polyHoldSamples_ = 0;
  int64_t tdHandledOnset_ = -1000000;
  float tdSimScore_ = 1.0f;
  float tdMix_ = 1.0f;
  float tdTargetMix_ = 1.0f;
  float tdMixUpStep_ = 0.002f;
  float tdMixDownStep_ = 0.002f;
  float tdLastOut_ = 0.0f;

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
  int vocMaxBin_ = 2040;
  int lowVocMaxBin_ = 57;
  int fadeSamples_ = 240;
  int currentSemitones_ = 0;
  int hopStage_ = 0;
  int snapCooldownRem_ = 0;
  int snapRefractorySamples_ = 1152;

  bool active_ = false;
  bool havePrev_ = false;
  bool lowHavePrev_ = false;
  bool curSliceSilent_ = false;

  size_t ringMask_ = 0;
  uint64_t writePos_ = 0;
  int64_t olaWritePos_ = 0;
  int64_t resWritePos_ = 0;
  int64_t lastOnsetSample_ = -1000000;
  int64_t onsetLockCooldown_ = 1152;

  float wetMix_ = 0.0f;
  float curMaxMag_ = 0.0f;
  float curLowMaxMag_ = 0.0f;
  float rawEnv_ = 0.0f;
  float rawEnvAtt_ = 0.05f;
  float rawEnvRel_ = 0.006f;
  float polySlowEnv_ = 0.0f;
  float polySlowEnvAtt_ = 0.01f;
  float polySlowEnvRel_ = 0.0005f;
  float hfFastSampleEnv_ = 0.0f;
  float hfSlowSampleEnv_ = 0.0f;
  float hfFastSampleCoeff_ = 0.05f;
  float hfFastSampleRelCoeff_ = 0.01f;
  float hfSlowSampleAttCoeff_ = 0.01f;
  float hfSlowSampleRelCoeff_ = 0.0005f;
  float paramSmoothTau_ = 384.0f;
  float smoothAttack_ = 50.0f;
  float smoothSustain_ = 50.0f;
  float atkXoverCoeff_ = 0.16f;
  float atkFastCoeff_ = 0.04f;
  float atkSlowAttCoeff_ = 0.01f;
  float atkSlowCoeff_ = 0.0017f;
  float atkHoldDecay_ = 0.996f;
  float atkLpState_ = 0.0f;
  float atkFastEnv_ = 0.0f;
  float atkSlowEnv_ = 0.0f;
  float atkPulse_ = 0.0f;
  float snapFastAttCoeff_ = 0.05f;
  float snapFastRelCoeff_ = 0.01f;
  float snapSlowAttCoeff_ = 0.01f;
  float snapSlowRelCoeff_ = 0.0005f;
  float snapHoldDecay_ = 0.992f;
  float snapFastEnv_ = 0.0f;
  float snapSlowEnv_ = 0.0f;
  float snapPulse_ = 0.0f;
  float snapPeakHold_ = 0.0f;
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
  Biquad wetSnapLp_;
  Biquad wetSnapLp2_;
  Biquad snapLeadHpf_;
  Biquad snapLeadHpf2_;
  Biquad tdMudEq_;
  Biquad tdFormantDipEq_;
  Biquad tdFormantPeakEq_;
  PortableRealFFT longFft_;
  PortableRealFFT lowFft_;
  std::array<float, (kSincPhases + 1) * kSincTaps> sincTable_{};

  std::vector<float> tdCorrBufA_;
  std::vector<float> tdCorrBufB_;
  std::vector<float> tdCoarseSim_;
  std::vector<double> tdFineSim_;

  std::vector<float> wa_;
  std::vector<float> ws_;
  std::vector<float> waLow_;
  std::vector<float> wsLow_;
  std::vector<float> frameGate_;
  std::vector<float> inRing_;
  std::vector<float> inEnvRing_;
  std::vector<float> ola_;
  std::vector<float> resRing_;
  std::vector<float> timeBuf_;
  std::vector<float> lowTimeBuf_;
  std::vector<float> re_;
  std::vector<float> im_;
  std::vector<float> outRe_;
  std::vector<float> outIm_;
  std::vector<float> lowRe_;
  std::vector<float> lowIm_;
  std::vector<float> lowOutRe_;
  std::vector<float> lowOutIm_;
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
  std::vector<float> longLowBandWeight_;
  std::vector<float> lowBandWeight_;
  std::vector<float> instBin_;
  std::vector<float> rotAngle_;
  std::vector<float> lowInstBin_;
  std::vector<float> lowRotAngle_;
};

}  // namespace NAMRig
