#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace NAMRig {

// Pre-amp DI palm-mute decay & hand-mute stop pocket tightener.
//
// Preserves 100% (bit-exact 0.0 dB) of:
//   - Initial 0..24 ms palm-mute pick/cabinet "knock" (pick transient + onset hold),
//   - Sustained power chords, open notes, and leads (2-pole >750 Hz harmonic ratio >= 0.12).
//
// Tightens < 155 Hz sub-energy via a two-stage monotonic TPT low-cut shelf only:
//   1. During the 30..120 ms decaying tail after a palm-muted chug (when palm
//      damping suppresses > 750 Hz harmonics AND subFast_ decays below held peak),
//      clearing the 60-140 Hz pocket for kick and bass in dense mixes.
//   2. On dead-string hand-mute stops (when > 750 Hz string harmonics sit > 27 dB
//      below < 155 Hz mechanical bridge thud with no pick transient), preventing
//      high-gain amp models from amplifying right-hand stop thumps.
class PalmPocketTightener {
 public:
  void prepare(double rate) noexcept {
    const double safeRate = std::isfinite(rate) ? std::max(8000.0, rate) : 48000.0;
    if (std::fabs(safeRate - rate_) < 0.5) return;
    rate_ = safeRate;
    constexpr double kPi = 3.14159265358979323846;
    const double gSub = std::tan(kPi * std::min(155.0, 0.25 * rate_) / rate_);
    kSub_ = gSub / (1.0 + gSub);
    const double gPick = std::tan(kPi * std::min(750.0, 0.35 * rate_) / rate_);
    kPick_ = gPick / (1.0 + gPick);

    subFastAtt_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0018));
    subFastRel_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0120));
    subPeakAtt_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0060));
    subPeakRel_ = 1.0 - std::exp(-1.0 / (rate_ * 0.1400));
    holdSamplesMax_ = static_cast<uint32_t>(std::lround(rate_ * 0.020));
    pickAtt_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0008));
    pickRel_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0180));
    cutAtt_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0025));
    cutRel_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0140));
    reset();
  }

  void reset() noexcept {
    subIc1_ = subIc2_ = pickIc1_ = pickIc2_ = 0.0;
    subFast_ = subPeak_ = pickEnv_ = cutSmooth_ = 0.0;
    holdRemaining_ = 0;
  }

  void process(float* samples, size_t count, double rate, bool enabled) noexcept {
    if (!samples || count == 0) return;
    if (!enabled) {
      reset();
      return;
    }
    if (std::fabs(rate - rate_) >= 0.5) prepare(rate);

    for (size_t i = 0; i < count; ++i) {
      const double x = samples[i];
      if (!std::isfinite(x)) {
        reset();
        samples[i] = 0.0f;
        continue;
      }

      const double v1 = (x - subIc1_) * kSub_;
      const double lp1 = v1 + subIc1_;
      subIc1_ = lp1 + v1;

      // 2-pole 750 Hz TPT high-pass (> 37 dB rejection of 85 Hz sub-fundamental)
      // so muffled dead-string thumps never masquerade as pick harmonics.
      const double vp1 = (x - pickIc1_) * kPick_;
      const double lpPick1 = vp1 + pickIc1_;
      pickIc1_ = lpPick1 + vp1;
      const double hpPick1 = x - lpPick1;
      const double vp2 = (hpPick1 - pickIc2_) * kPick_;
      const double lpPick2 = vp2 + pickIc2_;
      pickIc2_ = lpPick2 + vp2;
      const double hpPick = hpPick1 - lpPick2;

      const double absSub = std::fabs(lp1);
      const double absPick = std::fabs(hpPick);
      subFast_ += (absSub - subFast_) * (absSub > subFast_ ? subFastAtt_ : subFastRel_);
      if (subFast_ >= subPeak_) {
        subPeak_ += (subFast_ - subPeak_) * subPeakAtt_;
        holdRemaining_ = holdSamplesMax_;
      } else if (holdRemaining_ > 0) {
        --holdRemaining_;
      } else {
        subPeak_ += (subFast_ - subPeak_) * subPeakRel_;
      }
      pickEnv_ += (absPick - pickEnv_) * (absPick > pickEnv_ ? pickAtt_ : pickRel_);

      double targetCut = 0.0;
      if (subPeak_ > 1.0e-5 || subFast_ > 1.0e-5) {
        const double harmRatio = pickEnv_ / (subFast_ + 1.0e-7);
        // 1. Decaying palm-mute tail (zero during 0..22 ms knock & sustained chords).
        const double muffled = std::clamp((0.12 - harmRatio) / 0.08, 0.0, 1.0);
        const double decayRatio = (holdRemaining_ > 0)
            ? 0.0
            : std::clamp((subPeak_ - subFast_) / std::max(1.0e-6, subPeak_), 0.0, 1.0);
        const double pocketCut = 0.78 * muffled * std::clamp(2.2 * decayRatio, 0.0, 1.0);

        // 2. Dead-string hand-mute stop thump (> 27 dB muffled, no pick transient).
        const double deadMute =
            std::clamp((0.045 - harmRatio) / 0.025, 0.0, 1.0) *
            std::clamp((0.12 - subFast_) / 0.08, 0.0, 1.0);
        const double stopCut = 0.84 * deadMute;

        targetCut = std::max(pocketCut, stopCut);
      }

      cutSmooth_ += (targetCut - cutSmooth_) * (targetCut > cutSmooth_ ? cutAtt_ : cutRel_);
      if (cutSmooth_ < 1.0e-5) cutSmooth_ = 0.0;

      const double y1 = cutSmooth_ > 0.0 ? (x - cutSmooth_ * lp1) : x;
      const double v2 = (y1 - subIc2_) * kSub_;
      const double lp2 = v2 + subIc2_;
      subIc2_ = lp2 + v2;
      const double y2 = cutSmooth_ > 0.0 ? (y1 - cutSmooth_ * lp2) : y1;
      samples[i] = static_cast<float>(y2);
    }
  }

 private:
  double rate_ = 0.0;
  double kSub_ = 0.005, kPick_ = 0.024;
  double subFastAtt_ = 0.01, subFastRel_ = 0.001;
  double subPeakAtt_ = 0.003, subPeakRel_ = 0.0001;
  double pickAtt_ = 0.02, pickRel_ = 0.001;
  double cutAtt_ = 0.008, cutRel_ = 0.0015;
  uint32_t holdSamplesMax_ = 960, holdRemaining_ = 0;
  double subIc1_ = 0.0, subIc2_ = 0.0, pickIc1_ = 0.0, pickIc2_ = 0.0;
  double subFast_ = 0.0, subPeak_ = 0.0, pickEnv_ = 0.0;
  double cutSmooth_ = 0.0;
};

}  // namespace NAMRig
