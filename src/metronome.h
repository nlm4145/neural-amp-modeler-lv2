#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace NAMRig::Metronome {

inline constexpr double kMinBpm = 30.0;
inline constexpr double kMaxBpm = 300.0;
inline constexpr double kDefaultBpm = 120.0;
inline constexpr int kMinBeats = 1;
inline constexpr int kMaxBeats = 8;
inline constexpr int kDefaultBeats = 4;
inline constexpr int kMinSubdivision = 1;
inline constexpr int kMaxSubdivision = 4;
inline constexpr int kDefaultSubdivision = 1;
inline constexpr float kMaxGain = 2.0f; // +6 dB
inline constexpr float kDefaultGain = 0.2511886f; // -12 dB

// Real-time-safe, zero-allocation click generator and sample-accurate clock.
class Engine {
 public:
  void reset(double sampleRate) {
    sampleRate_ = sampleRate > 1000.0 ? sampleRate : 48000.0;
    enabled_ = false;
    sampleCounter_ = 0.0;
    currentBeat_ = 0;
    currentSub_ = 0;
    lastPublishedBeat_ = -1;
    clickActive_ = false;
    clickPhase_ = 0.0;
    clickEnv_ = 0.0f;
    clickAttack_ = 0.0f;
    clickAmp_ = 0.0f;
    clickFreq_ = 1046.5;
    clickDecayCoeff_ = 0.999f;
    smoothGain_ = targetGain_;
  }

  void setEnabled(bool on) {
    if (on && !enabled_) {
      enabled_ = true;
      // Snap gain when starting from silence so beat 1 hits at full configured level.
      if (!clickActive_) smoothGain_ = targetGain_;
      // Trigger beat 1 immediately on the first sample after starting.
      sampleCounter_ = 0.0;
      currentBeat_ = 0;
      currentSub_ = 0;
      lastPublishedBeat_ = -1;
    } else if (!on) {
      enabled_ = false;
    }
  }

  void setBpm(double bpm) {
    if (!std::isfinite(bpm)) return;
    bpm_ = std::clamp(bpm, kMinBpm, kMaxBpm);
    clampCounter();
  }

  void setBeatsPerBar(int beats) {
    beatsPerBar_ = std::clamp(beats, kMinBeats, kMaxBeats);
    if (currentBeat_ >= beatsPerBar_) currentBeat_ = 0;
  }

  void setSubdivision(int sub) {
    subdivision_ = std::clamp(sub, kMinSubdivision, kMaxSubdivision);
    if (currentSub_ >= subdivision_) currentSub_ = 0;
    clampCounter();
  }

  void setAccent(bool accent) { accent_ = accent; }

  void setTargetGain(float gain) {
    if (!std::isfinite(gain)) return;
    targetGain_ = std::clamp(gain, 0.0f, kMaxGain);
  }

  bool isEnabled() const { return enabled_; }
  double bpm() const { return bpm_; }
  int beatsPerBar() const { return beatsPerBar_; }
  int subdivision() const { return subdivision_; }
  bool accent() const { return accent_; }
  float targetGain() const { return targetGain_; }
  bool isAudible() const { return enabled_ || clickActive_; }

  // Mixes sample-accurate metronome clicks into stereo output buffers.
  // If a new main beat fires during this block, sets *beatOut to that 0-based
  // beat index and returns true. If stopped after previously publishing a beat,
  // sets *beatOut to -1 and returns true once so the UI clears its beat LED.
  bool processAdd(float* outL, float* outR, uint32_t count, int* beatOut = nullptr) {
    bool beatChanged = false;
    if (!enabled_ && lastPublishedBeat_ != -1) {
      lastPublishedBeat_ = -1;
      if (beatOut) *beatOut = -1;
      beatChanged = true;
    }
    if (!enabled_ && !clickActive_) return beatChanged;

    const double sr = sampleRate_ > 1000.0 ? sampleRate_ : 48000.0;
    const double samplesPerSub = (sr * 60.0) / (bpm_ * (double)subdivision_);
    const float gainCoeff = (float)(1.0 - std::exp(-1.0 / (sr * 0.010)));
    const float attackStep = (float)(1.0 / std::max(1.0, sr * 0.0008)); // 0.8 ms de-click attack
    constexpr double kTwoPi = 6.283185307179586;

    for (uint32_t i = 0; i < count; ++i) {
      if (enabled_) {
        if (sampleCounter_ <= 0.0) {
          const bool isMainBeat = (currentSub_ == 0);
          const bool isAccent = isMainBeat && accent_ && (beatsPerBar_ > 1) && (currentBeat_ == 0);
          triggerClick(isAccent, isMainBeat, sr);
          if (isMainBeat) {
            lastPublishedBeat_ = currentBeat_;
            if (beatOut) *beatOut = currentBeat_;
            beatChanged = true;
          }
          ++currentSub_;
          if (currentSub_ >= subdivision_) {
            currentSub_ = 0;
            currentBeat_ = (currentBeat_ + 1) % beatsPerBar_;
          }
          sampleCounter_ += samplesPerSub;
        }
        sampleCounter_ -= 1.0;
      }

      smoothGain_ += gainCoeff * (targetGain_ - smoothGain_);

      if (clickActive_) {
        clickAttack_ = std::min(1.0f, clickAttack_ + attackStep);
        // Woodblock-like click: fundamental + subtle 2nd harmonic for clarity through guitar.
        const float wave = (float)(std::sin(clickPhase_) + 0.25 * std::sin(2.0 * clickPhase_));
        const float raw = smoothGain_ * clickAmp_ * clickAttack_ * clickEnv_ * wave;
        // Smooth C1 soft-knee limiter above 0.8 so hot click levels stay punchy without clipping.
        float sample = raw;
        const float mag = std::abs(raw);
        if (mag > 0.8f) {
          const float over = (mag - 0.8f) / 0.2f;
          sample = std::copysign(0.8f + 0.2f * std::tanh(over), raw);
        }
        outL[i] += sample;
        outR[i] += sample;

        clickPhase_ += kTwoPi * clickFreq_ / sr;
        if (clickPhase_ >= kTwoPi) clickPhase_ -= kTwoPi;
        clickEnv_ *= clickDecayCoeff_;
        if (clickEnv_ < 1e-5f) {
          clickEnv_ = 0.0f;
          clickActive_ = false;
        }
      }
    }
    return beatChanged;
  }

 private:
  void clampCounter() {
    if (!enabled_) return;
    const double sr = sampleRate_ > 1000.0 ? sampleRate_ : 48000.0;
    const double maxSamples = (sr * 60.0) / (bpm_ * (double)subdivision_);
    if (sampleCounter_ > maxSamples) sampleCounter_ = maxSamples;
  }

  void triggerClick(bool isAccent, bool isMainBeat, double sr) {
    clickActive_ = true;
    clickPhase_ = 0.0;
    clickEnv_ = 1.0f;
    clickAttack_ = 0.0f;
    if (isAccent) {
      clickFreq_ = 1567.98; // G6
      clickAmp_ = 0.95f;
      clickDecayCoeff_ = (float)std::exp(-1.0 / (sr * 0.020));
    } else if (isMainBeat) {
      clickFreq_ = 1046.50; // C6
      clickAmp_ = 0.72f;
      clickDecayCoeff_ = (float)std::exp(-1.0 / (sr * 0.016));
    } else {
      clickFreq_ = 783.99; // G5
      clickAmp_ = 0.45f;
      clickDecayCoeff_ = (float)std::exp(-1.0 / (sr * 0.011));
    }
  }

  double sampleRate_ = 48000.0;
  bool enabled_ = false;
  double bpm_ = kDefaultBpm;
  int beatsPerBar_ = kDefaultBeats;
  int subdivision_ = kDefaultSubdivision;
  bool accent_ = true;
  float targetGain_ = kDefaultGain;
  float smoothGain_ = kDefaultGain;

  double sampleCounter_ = 0.0;
  int currentBeat_ = 0;
  int currentSub_ = 0;
  int lastPublishedBeat_ = -1;

  bool clickActive_ = false;
  double clickPhase_ = 0.0;
  double clickFreq_ = 1046.5;
  float clickEnv_ = 0.0f;
  float clickAttack_ = 0.0f;
  float clickAmp_ = 0.0f;
  float clickDecayCoeff_ = 0.999f;
};

// Rolling tap-tempo calculator (resets after 2.0 s idle gap).
class TapTempo {
 public:
  void reset() { count_ = 0; }

  // Records a tap at `nowSeconds`. Returns the estimated BPM (clamped to
  // [kMinBpm, kMaxBpm]) once at least two taps have been recorded, or 0.0 on
  // the first tap after a reset/timeout.
  double tap(double nowSeconds) {
    if (!std::isfinite(nowSeconds)) return 0.0;
    if (count_ > 0) {
      const double dt = nowSeconds - taps_[count_ - 1];
      if (dt <= 0.05 || dt > 2.0) {
        count_ = 0;
      }
    }
    if (count_ < kMaxTaps) {
      taps_[count_++] = nowSeconds;
    } else {
      for (size_t i = 1; i < kMaxTaps; ++i) taps_[i - 1] = taps_[i];
      taps_[kMaxTaps - 1] = nowSeconds;
    }
    if (count_ < 2) return 0.0;
    const double span = taps_[count_ - 1] - taps_[0];
    if (span <= 0.0) return 0.0;
    const double avgInterval = span / (double)(count_ - 1);
    return std::clamp(60.0 / avgInterval, kMinBpm, kMaxBpm);
  }

 private:
  static constexpr size_t kMaxTaps = 8;
  std::array<double, kMaxTaps> taps_{};
  size_t count_ = 0;
};

} // namespace NAMRig::Metronome
