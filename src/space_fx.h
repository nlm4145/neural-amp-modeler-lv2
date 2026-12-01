#pragma once

#include "align_delay_table.h"
#include "amp_engine_mode.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace NAMRig {

// 8-tap Hamming-windowed sinc kernels for fractional delays, tabulated at
// kSteps fractional positions and normalized to unity DC gain. Built once at
// load time so the audio thread never evaluates sin/cos per sample.
struct Sinc8Table {
  static constexpr int kTaps = 8;
  static constexpr int kFirstTap = -3;
  static constexpr int kSteps = 256;
  float weights[kSteps + 1][kTaps];
  Sinc8Table() {
    constexpr double kPi = 3.14159265358979323846;
    for (int step = 0; step <= kSteps; ++step) {
      const double frac = static_cast<double>(step) / kSteps;
      const double sinPiFrac = std::sin(kPi * frac);
      double norm = 0.0;
      for (int t = 0; t < kTaps; ++t) {
        const int k = kFirstTap + t;
        const double x = static_cast<double>(k) - frac;
        const double sign = ((k & 1) == 0) ? -1.0 : 1.0;
        const double s = std::fabs(x) < 1.0e-9 ? 1.0 : sign * sinPiFrac / (kPi * x);
        const double w = 0.54 + 0.46 * std::cos(kPi * x / 4.0);
        weights[step][t] = static_cast<float>(s * w);
        norm += s * w;
      }
      const float scale = norm != 0.0 ? static_cast<float>(1.0 / norm) : 1.0f;
      for (int t = 0; t < kTaps; ++t) weights[step][t] *= scale;
    }
  }
};
inline const Sinc8Table kSinc8Table;

// Circular delay line with integer, 4-point cubic, and windowed-sinc / LS-FIR
// interpolated reads. Delay values are clamped to the allocated length so a
// stale or non-finite control value can never read outside the buffer or trigger UB.
class DelayLine {
 public:
  void allocate(size_t samples) {
    capacity_ = samples;
    buffer_.assign(std::max<size_t>(samples, 32) + 32, 0.0f);
    write_ = 0;
  }
  void clear() {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    write_ = 0;
  }
  size_t capacity() const { return capacity_; }
  void write(float x) {
    buffer_[write_] = x;
    write_ = write_ + 1 == buffer_.size() ? 0 : write_ + 1;
  }
  // delay 0 returns the most recently written sample, so a write-then-read
  // caller gets exactly the delay it requested.
  float read(size_t delay) const {
    delay = std::min(delay, capacity());
    const size_t n = buffer_.size();
    return buffer_[(write_ + n - 1 - delay) % n];
  }
  // 4-point Catmull-Rom cubic interpolation (C1 continuous). At a half-sample
  // offset it is about -1 dB at a quarter of the sample rate, against -3 dB
  // for linear interpolation; good enough for reverb and echo taps.
  float readFrac(double delay) const {
    delay = clampDelay(delay);
    const size_t whole = static_cast<size_t>(delay);
    const float frac = static_cast<float>(delay - static_cast<double>(whole));
    if (frac <= 1.0e-6f) {
      return read(whole);
    }
    if (frac >= 1.0f - 1.0e-6f) {
      return read(whole + 1);
    }
    if (whole == 0) {
      const float a = read(0);
      const float b = read(1);
      return a + (b - a) * frac;
    }
    const float ym1 = read(whole - 1);
    const float y0  = read(whole);
    const float y1  = read(whole + 1);
    const float y2  = read(whole + 2);

    const float c0 = y0;
    const float c1 = 0.5f * (y1 - ym1);
    const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
    const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);

    return ((c3 * frac + c2) * frac + c1) * frac + c0;
  }

  // 8-tap windowed-sinc interpolation for echo/reverb taps, with causal LS-FIR
  // below 3 samples whenever the line can hold the full 32-tap causal window.
  float readSinc8(double delay) const {
    delay = clampDelay(delay);
    const size_t whole = static_cast<size_t>(delay);
    const float frac = static_cast<float>(delay - static_cast<double>(whole));
    if (frac <= 1.0e-6f) {
      return read(whole);
    }
    if (frac >= 1.0f - 1.0e-6f) {
      return read(whole + 1);
    }
    if (whole < 3) {
      if (capacity_ >= static_cast<size_t>(AlignDelayTables::kTaps - 1)) {
        return readCausalAlign(delay);
      }
      return readFrac(delay);
    }

    const float position = frac * Sinc8Table::kSteps;
    const int row = std::clamp(static_cast<int>(position), 0, Sinc8Table::kSteps - 1);
    const float blend = std::clamp(position - static_cast<float>(row), 0.0f, 1.0f);
    const size_t firstDelay = whole - static_cast<size_t>(-Sinc8Table::kFirstTap);
    return readInterpolatedKernel(firstDelay, kSinc8Table.weights[row],
                                  kSinc8Table.weights[row + 1], blend,
                                  Sinc8Table::kTaps);
  }

  // High-precision cabinet alignment reader: 32-tap causal LS-FIR below 15
  // samples (zero lookahead latency, continuous across sample boundaries) and
  // symmetric 32-tap Kaiser-windowed sinc (beta = 7.0) at >= 15 samples.
  float readAlign(double delay) const {
    delay = clampDelay(delay);
    const size_t whole = static_cast<size_t>(delay);
    const float frac = static_cast<float>(delay - static_cast<double>(whole));
    if (frac <= 1.0e-6f) {
      return read(whole);
    }
    if (frac >= 1.0f - 1.0e-6f) {
      return read(whole + 1);
    }
    if (capacity_ < static_cast<size_t>(AlignDelayTables::kTaps - 1)) {
      return readFrac(delay);
    }
    if (whole < static_cast<size_t>(AlignDelayTables::kCausalMaxDelay)) {
      return readCausalAlign(delay);
    }

    const float position = frac * AlignDelayTables::kSincSteps;
    const int row = std::clamp(static_cast<int>(position), 0, AlignDelayTables::kSincRows - 2);
    const float blend = std::clamp(position - static_cast<float>(row), 0.0f, 1.0f);
    const size_t firstDelay = whole - static_cast<size_t>(-AlignDelayTables::kSincFirstTap);
    return readInterpolatedKernel(firstDelay, kAlignSincWeights[row],
                                  kAlignSincWeights[row + 1], blend,
                                  AlignDelayTables::kTaps);
  }

 private:
  double clampDelay(double delay) const {
    if (!(delay > 0.0)) {
      return 0.0;
    }
    const double cap = static_cast<double>(capacity_);
    return delay < cap ? delay : cap;
  }

  float readCausalAlign(double delay) const {
    delay = clampDelay(delay);
    const float position = static_cast<float>(delay) * AlignDelayTables::kCausalSteps;
    const int row = std::clamp(static_cast<int>(position), 0, AlignDelayTables::kCausalRows - 2);
    const float blend = std::clamp(position - static_cast<float>(row), 0.0f, 1.0f);
    return readInterpolatedKernel(0, kAlignCausalWeights[row],
                                  kAlignCausalWeights[row + 1], blend,
                                  AlignDelayTables::kTaps);
  }

  float readInterpolatedKernel(size_t firstDelay, const float* lower,
                               const float* upper, float blend,
                               int taps) const {
    float sum = 0.0f;
    if (firstDelay + static_cast<size_t>(taps - 1) <= capacity_ &&
        buffer_.size() >= static_cast<size_t>(taps)) {
      const size_t n = buffer_.size();
      size_t idx = (write_ + n - 1 - firstDelay) % n;
      for (int t = 0; t < taps; ++t) {
        const float weight = lower[t] + (upper[t] - lower[t]) * blend;
        sum += weight * buffer_[idx];
        idx = idx == 0 ? n - 1 : idx - 1;
      }
      return sum;
    }
    for (int t = 0; t < taps; ++t) {
      const float weight = lower[t] + (upper[t] - lower[t]) * blend;
      sum += weight * read(firstDelay + static_cast<size_t>(t));
    }
    return sum;
  }

  std::vector<float> buffer_;
  size_t capacity_ = 0;
  size_t write_ = 0;
};

// Short stereo alignment delay for either cabinet (0 .. maxMs).
class AlignDelay {
 public:
  void initialize(double rate, double maxMs) {
    rate_ = (std::isfinite(rate) && rate > 0.0) ? rate : 48000.0;
    const double safeMaxMs = (std::isfinite(maxMs) && maxMs > 0.0) ? maxMs : 0.0;
    maxSamples_ = rate_ * safeMaxMs * 0.001;
    // Extra headroom guarantees readAlign's 32-tap causal and Kaiser windows
    // never clamp at the far boundary of [0, maxSamples_].
    const size_t alloc = std::max<size_t>(
        static_cast<size_t>(std::ceil(maxSamples_)) + 24, 64);
    left_.allocate(alloc);
    right_.allocate(alloc);
    smoothed_ = 0.0;
    primed_ = false;
    inputFadeLen_ = std::max<size_t>(1, static_cast<size_t>(std::lround(rate_ * 0.005)));
    inputFadePos_ = inputFadeLen_;
  }
  void reset() {
    left_.clear();
    right_.clear();
    smoothed_ = 0.0;
    primed_ = false;
    inputFadePos_ = inputFadeLen_;
  }
  void armFadeIn() noexcept {
    inputFadePos_ = 0;
  }
  void primeNextDelay() noexcept { primed_ = false; }
  void process(float* left, float* right, size_t count, float delayMs) {
    const double safeMs = std::isnan(delayMs) ? 0.0 : static_cast<double>(delayMs);
    const double target = std::max(0.0, std::min(maxSamples_, safeMs * 0.001 * rate_));
    if (!primed_) {
      smoothed_ = target;
      primed_ = true;
    }
    if (target == 0.0 && smoothed_ == 0.0) {
      for (size_t i = 0; i < count; ++i) {
        const float g = nextFadeGain();
        left[i] *= g;
        right[i] *= g;
        left_.write(left[i]);
        right_.write(right[i]);
      }
      return;
    }
    const double coeff = 1.0 - std::exp(-1.0 / (rate_ * 0.020));
    for (size_t i = 0; i < count; ++i) {
      smoothed_ += (target - smoothed_) * coeff;
      if (std::fabs(target - smoothed_) < 1.0e-3) smoothed_ = target;
      const float g = nextFadeGain();
      left_.write(left[i] * g);
      right_.write(right[i] * g);
      left[i] = left_.readAlign(smoothed_);
      right[i] = right_.readAlign(smoothed_);
    }
  }

 private:
  float nextFadeGain() noexcept {
    if (inputFadePos_ >= inputFadeLen_) return 1.0f;
    constexpr double kPi = 3.14159265358979323846;
    const double t = static_cast<double>(inputFadePos_++) / static_cast<double>(inputFadeLen_);
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * t));
  }

  double rate_ = 48000.0;
  double maxSamples_ = 0.0;
  double smoothed_ = 0.0;
  bool primed_ = false;
  size_t inputFadePos_ = 240;
  size_t inputFadeLen_ = 240;
  DelayLine left_, right_;
};

// Stereo delay with a damped, softly limited feedback path. Mix 0 is an exact
// bypass; the lines are cleared while bypassed so re-engaging starts silent.
class StereoDelay {
 public:
  void initialize(double rate) {
    rate_ = rate > 0.0 ? rate : 48000.0;
    const size_t capacity = static_cast<size_t>(std::ceil(rate_ * 2.1)) + 8;
    left_.allocate(capacity);
    right_.allocate(capacity);
    reset();
  }
  void reset() {
    left_.clear();
    right_.clear();
    dampL_ = dampR_ = 0.0f;
    smoothedTime_ = 0.0;
    smoothedMix_ = 0.0f;
    cleared_ = true;
  }
  void process(float* left, float* right, size_t count, float timeMs,
               float feedbackPercent, float dampingPercent, float mixPercent) {
    const float mixTarget = clamp01(mixPercent * 0.01f);
    if (mixTarget <= 0.0f && smoothedMix_ <= 0.0f) {
      if (!cleared_) reset();
      return;
    }
    cleared_ = false;
    // A whole-sample delay makes the settled feedback path a plain read. An
    // interpolated read there loses treble on every repeat.
    const double timeTarget = std::round(std::max(4.0, std::min(
        static_cast<double>(left_.capacity()) - 8.0,
        static_cast<double>(timeMs) * 0.001 * rate_)));
    if (smoothedTime_ <= 0.0) smoothedTime_ = timeTarget;
    const float feedback = clamp01(feedbackPercent * 0.01f) * 0.95f;
    const double cutoff = 12000.0 * std::pow(0.125, clamp01(dampingPercent * 0.01f));
    const float dampCoeff = static_cast<float>(1.0 - std::exp(-2.0 * kPi * cutoff / rate_));
    const double timeCoeff = 1.0 - std::exp(-1.0 / (rate_ * 0.080));
    const float mixCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (rate_ * 0.020)));
    for (size_t i = 0; i < count; ++i) {
      smoothedTime_ += (timeTarget - smoothedTime_) * timeCoeff;
      if (std::fabs(timeTarget - smoothedTime_) < 1.0e-3) smoothedTime_ = timeTarget;
      smoothedMix_ += (mixTarget - smoothedMix_) * mixCoeff;
      if (std::fabs(mixTarget - smoothedMix_) < 1.0e-4f) smoothedMix_ = mixTarget;
      // The read happens before this sample is written, so the line's newest
      // sample is already one behind the input.
      const double tapTime = smoothedTime_ - 1.0;
      const float tapL = left_.readSinc8(tapTime);
      const float tapR = right_.readSinc8(tapTime);
      dampL_ += (tapL - dampL_) * dampCoeff;
      dampR_ += (tapR - dampR_) * dampCoeff;
      left_.write(left[i] + soft(feedback * dampL_));
      right_.write(right[i] + soft(feedback * dampR_));
      left[i] += smoothedMix_ * tapL;
      right[i] += smoothedMix_ * tapR;
    }
  }

 private:
  static constexpr double kPi = 3.14159265358979323846;
  static float clamp01(float x) { return std::max(0.0f, std::min(1.0f, x)); }
  static float soft(float x) { return x / std::sqrt(1.0f + 0.25f * x * x); }

  double rate_ = 48000.0;
  DelayLine left_, right_;
  float dampL_ = 0.0f, dampR_ = 0.0f;
  double smoothedTime_ = 0.0;
  float smoothedMix_ = 0.0f;
  bool cleared_ = true;
};

// Plate reverb after Dattorro (1997) with an early-reflection cluster.
// Room controls the early reflections, Mix the plate tank. Both at zero is an
// exact bypass. When EngineMode::kUpgradeSpaceReverbAndRoom is enabled:
//   - All four tank allpasses are modulated by decorrelated dual-rate quadrature
//     LFOs (0.77 Hz & 1.19 Hz) via 32-tap Kaiser sinc reads (zero 12 kHz loss).
//   - A 120 Hz TPT high-pass before wet processing + 55 Hz tank TPT high-pass
//     keeps palm-muted low strings tight and mud-free.
//   - Room uses a dedicated true-stereo diffused 10-tap/ch studio room network
//     decoupled from bypassed Plate Size/Damping/Pre-Delay settings.
class PlateReverb {
 public:
  void initialize(double rate) {
    rate_ = rate > 0.0 ? rate : 48000.0;
    unit_ = rate_ / 29761.0;
    const double maxScale = unit_ * kMaxSize;
    predelay_.allocate(static_cast<size_t>(rate_ * 0.12) + 8);
    roomPreL_.allocate(static_cast<size_t>(rate_ * 0.12) + 8);
    roomPreR_.allocate(static_cast<size_t>(rate_ * 0.12) + 8);
    for (size_t i = 0; i < 4; ++i) inputAp_[i].allocate(sized(kInputAp[i], maxScale));
    early_.allocate(sized(48.0, rate_ * 0.001 * kMaxSize));
    const double ms = rate_ * 0.001;
    for (size_t i = 0; i < 2; ++i) {
      roomApDelayL_[i] = std::max<size_t>(1, static_cast<size_t>(std::lround(kRoomApMsL[i] * ms)));
      roomApDelayR_[i] = std::max<size_t>(1, static_cast<size_t>(std::lround(kRoomApMsR[i] * ms)));
      roomApL_[i].allocate(roomApDelayL_[i] + 8);
      roomApR_[i].allocate(roomApDelayR_[i] + 8);
    }
    for (size_t t = 0; t < kRoomTaps; ++t) {
      roomTapL_[t] = std::max<size_t>(1, static_cast<size_t>(std::lround(kRoomMsL[t] * ms)));
      roomTapR_[t] = std::max<size_t>(1, static_cast<size_t>(std::lround(kRoomMsR[t] * ms)));
    }
    roomEarlyL_.allocate(static_cast<size_t>(std::ceil(48.0 * ms)) + 8);
    roomEarlyR_.allocate(static_cast<size_t>(std::ceil(48.0 * ms)) + 8);
    // Extra +24 margin guarantees 32-tap Kaiser sinc (readAlign) never clamps.
    tankAp1_[0].allocate(sized(672.0 + 2.0 * kModDepth, maxScale) + 24);
    tankAp1_[1].allocate(sized(908.0 + 2.0 * kModDepth, maxScale) + 24);
    tankDelay1_[0].allocate(sized(4453.0, maxScale));
    tankDelay1_[1].allocate(sized(4217.0, maxScale));
    tankAp2_[0].allocate(sized(1800.0 + 2.0 * kModDepth2, maxScale) + 24);
    tankAp2_[1].allocate(sized(2656.0 + 2.0 * kModDepth2, maxScale) + 24);
    tankDelay2_[0].allocate(sized(3720.0, maxScale));
    tankDelay2_[1].allocate(sized(3163.0, maxScale));
    reset();
  }
  void reset() {
    predelay_.clear();
    roomPreL_.clear();
    roomPreR_.clear();
    early_.clear();
    roomEarlyL_.clear();
    roomEarlyR_.clear();
    for (size_t i = 0; i < 4; ++i) inputAp_[i].clear();
    for (size_t i = 0; i < 2; ++i) {
      roomApL_[i].clear();
      roomApR_[i].clear();
    }
    for (size_t b = 0; b < 2; ++b) {
      tankAp1_[b].clear();
      tankDelay1_[b].clear();
      tankAp2_[b].clear();
      tankDelay2_[b].clear();
      tankOut_[b] = 0.0f;
      damp_[b] = 0.0f;
      tankHpState_[b] = 0.0f;
    }
    inHpStateL_ = inHpStateR_ = 0.0f;
    bandwidth_ = 0.0f;
    earlyLpL_ = earlyLpR_ = 0.0f;
    roomLpL_ = roomLpR_ = 0.0f;
    lfoPhase_ = 0.0;
    lfoPhase2_ = 0.7;
    smoothedRoom_ = smoothedMix_ = 0.0f;
    smoothedSize_ = -1.0f;
    cleared_ = true;
  }
  void resetRoom() {
    early_.clear();
    roomPreL_.clear();
    roomPreR_.clear();
    roomEarlyL_.clear();
    roomEarlyR_.clear();
    for (size_t i = 0; i < 2; ++i) {
      roomApL_[i].clear();
      roomApR_[i].clear();
    }
    earlyLpL_ = earlyLpR_ = 0.0f;
    roomLpL_ = roomLpR_ = 0.0f;
    smoothedRoom_ = 0.0f;
  }
  void resetPlate() {
    for (size_t b = 0; b < 2; ++b) {
      tankAp1_[b].clear();
      tankDelay1_[b].clear();
      tankAp2_[b].clear();
      tankDelay2_[b].clear();
      tankOut_[b] = damp_[b] = tankHpState_[b] = 0.0f;
    }
    smoothedMix_ = 0.0f;
  }
  void process(float* left, float* right, size_t count, float roomPercent,
               float mixPercent, float decayPercent, float sizePercent,
               float dampingPercent, float predelayMs,
               bool roomEnabled = true, bool plateEnabled = true,
               bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeSpaceReverbAndRoom)) {
    const float roomTarget = roomEnabled ? clamp01(roomPercent * 0.01f) : 0.0f;
    const float mixTarget = plateEnabled ? clamp01(mixPercent * 0.01f) : 0.0f;
    // Independent rack bypasses must also suppress already-smoothed wet tails.
    if (!roomEnabled) smoothedRoom_ = 0.0f;
    if (!plateEnabled) smoothedMix_ = 0.0f;
    if (roomTarget <= 0.0f && mixTarget <= 0.0f &&
        smoothedRoom_ <= 0.0f && smoothedMix_ <= 0.0f) {
      if (!cleared_) reset();
      lastEnhanced_ = enhanced;
      return;
    }
    if (enhanced != lastEnhanced_) {
      const float keepRoom = smoothedRoom_, keepMix = smoothedMix_, keepSize = smoothedSize_;
      reset();
      smoothedRoom_ = keepRoom;
      smoothedMix_ = keepMix;
      smoothedSize_ = keepSize;
      lastEnhanced_ = enhanced;
    }
    cleared_ = false;
    const float sizeTarget = 0.6f + 0.8f * clamp01(sizePercent * 0.01f);
    if (smoothedSize_ < 0.0f) smoothedSize_ = sizeTarget;
    const float decay = 0.30f + 0.68f * clamp01(decayPercent * 0.01f);
    const double dampCutoff = 15000.0 * std::pow(0.1, clamp01(dampingPercent * 0.01f));
    const float dampCoeff = static_cast<float>(1.0 - std::exp(-2.0 * kPi * dampCutoff / rate_));
    const float bandwidthCoeff = static_cast<float>(1.0 - std::exp(-2.0 * kPi * 10000.0 / rate_));
    const double predelaySamples = std::max(1.0, std::min(rate_ * 0.1,
        static_cast<double>(predelayMs) * 0.001 * rate_));
    const size_t predelayInt = static_cast<size_t>(predelaySamples + 0.5);
    const float ctlCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (rate_ * 0.020)));
    const float sizeCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (rate_ * 0.250)));
    const double msUnit = rate_ * 0.001;

    if (!enhanced) {
      const double lfoStep = 2.0 * kPi * 0.9 / rate_;
      for (size_t i = 0; i < count; ++i) {
        smoothedRoom_ += (roomTarget - smoothedRoom_) * ctlCoeff;
        smoothedMix_ += (mixTarget - smoothedMix_) * ctlCoeff;
        if (std::fabs(roomTarget - smoothedRoom_) < 1.0e-4f) smoothedRoom_ = roomTarget;
        if (std::fabs(mixTarget - smoothedMix_) < 1.0e-4f) smoothedMix_ = mixTarget;
        smoothedSize_ += (sizeTarget - smoothedSize_) * sizeCoeff;
        if (std::fabs(sizeTarget - smoothedSize_) < 1.0e-4f) smoothedSize_ = sizeTarget;
        settled_ = smoothedSize_ == sizeTarget;
        const double scale = unit_ * smoothedSize_;
        const double earlyScale = msUnit * smoothedSize_;
        lfoPhase_ += lfoStep;
        if (lfoPhase_ > 2.0 * kPi) lfoPhase_ -= 2.0 * kPi;
        const double mod = kModDepth * scale * std::sin(lfoPhase_);

        const float input = 0.5f * (left[i] + right[i]);
        predelay_.write(input);
        const float pre = predelay_.read(predelayInt);
        bandwidth_ += (pre - bandwidth_) * bandwidthCoeff;
        float v = bandwidth_;
        v = allpass(inputAp_[0], v, kInputAp[0] * scale, 0.75f);
        v = allpass(inputAp_[1], v, kInputAp[1] * scale, 0.75f);
        v = allpass(inputAp_[2], v, kInputAp[2] * scale, 0.625f);
        v = allpass(inputAp_[3], v, kInputAp[3] * scale, 0.625f);

        early_.write(v);
        float earlyL = 0.0f, earlyR = 0.0f;
        for (size_t t = 0; t < 5; ++t) {
          earlyL += kEarlyGainL[t] * tap(early_, kEarlyMsL[t] * earlyScale);
          earlyR += kEarlyGainR[t] * tap(early_, kEarlyMsR[t] * earlyScale);
        }
        earlyLpL_ += (earlyL - earlyLpL_) * dampCoeff;
        earlyLpR_ += (earlyR - earlyLpR_) * dampCoeff;

        const float inL = v + decay * tankOut_[1];
        const float inR = v + decay * tankOut_[0];
        float a = modulatedAllpassSinc8(tankAp1_[0], inL, 672.0 * scale + mod, -0.7f);
        tankDelay1_[0].write(a);
        damp_[0] += (tap(tankDelay1_[0], 4453.0 * scale) - damp_[0]) * dampCoeff;
        a = allpass(tankAp2_[0], damp_[0] * decay, 1800.0 * scale, 0.5f);
        tankDelay2_[0].write(a);
        float b = modulatedAllpassSinc8(tankAp1_[1], inR, 908.0 * scale - mod, -0.7f);
        tankDelay1_[1].write(b);
        damp_[1] += (tap(tankDelay1_[1], 4217.0 * scale) - damp_[1]) * dampCoeff;
        b = allpass(tankAp2_[1], damp_[1] * decay, 2656.0 * scale, 0.5f);
        tankDelay2_[1].write(b);
        tankOut_[0] = tap(tankDelay2_[0], 3720.0 * scale);
        tankOut_[1] = tap(tankDelay2_[1], 3163.0 * scale);

        const float tankL = 0.6f * (tap(tankDelay1_[1], 266.0 * scale) +
                                    tap(tankDelay1_[1], 2974.0 * scale) -
                                    tap(tankAp2_[1], 1913.0 * scale) +
                                    tap(tankDelay2_[1], 1996.0 * scale) -
                                    tap(tankDelay1_[0], 1990.0 * scale) -
                                    tap(tankAp2_[0], 187.0 * scale) -
                                    tap(tankDelay2_[0], 1066.0 * scale));
        const float tankR = 0.6f * (tap(tankDelay1_[0], 353.0 * scale) +
                                    tap(tankDelay1_[0], 3627.0 * scale) -
                                    tap(tankAp2_[0], 1228.0 * scale) +
                                    tap(tankDelay2_[0], 2673.0 * scale) -
                                    tap(tankDelay1_[1], 2111.0 * scale) -
                                    tap(tankAp2_[1], 335.0 * scale) -
                                    tap(tankDelay2_[1], 121.0 * scale));

        left[i] += 0.35f * smoothedRoom_ * earlyLpL_ + smoothedMix_ * tankL;
        right[i] += 0.35f * smoothedRoom_ * earlyLpR_ + smoothedMix_ * tankR;
      }
      return;
    }

    // ---- Upgraded dual-rate quadrature Plate + independent True-Stereo Room ----
    const double lfoStep1 = 2.0 * kPi * 0.77 / rate_;
    const double lfoStep2 = 2.0 * kPi * 1.19 / rate_;
    // Bilinear TPT high-pass (exact unity Nyquist gain — zero 8-12 kHz tank loss).
    const float inHpG = static_cast<float>(std::tan(kPi * std::min(120.0, 0.25 * rate_) / rate_));
    const float inHpK = 1.0f / (1.0f + inHpG);
    const float tankHpG = static_cast<float>(std::tan(kPi * std::min(55.0, 0.25 * rate_) / rate_));
    const float tankHpK = 1.0f / (1.0f + tankHpG);
    const float roomAirCoeff = static_cast<float>(
        1.0 - std::exp(-2.0 * kPi * std::min(6800.0, 0.42 * rate_) / rate_));
    const bool plateActive = plateEnabled && (mixTarget > 0.0f || smoothedMix_ > 0.0f);

    for (size_t i = 0; i < count; ++i) {
      smoothedRoom_ += (roomTarget - smoothedRoom_) * ctlCoeff;
      smoothedMix_ += (mixTarget - smoothedMix_) * ctlCoeff;
      if (std::fabs(roomTarget - smoothedRoom_) < 1.0e-4f) smoothedRoom_ = roomTarget;
      if (std::fabs(mixTarget - smoothedMix_) < 1.0e-4f) smoothedMix_ = mixTarget;
      smoothedSize_ += (sizeTarget - smoothedSize_) * sizeCoeff;
      if (std::fabs(sizeTarget - smoothedSize_) < 1.0e-4f) smoothedSize_ = sizeTarget;
      settled_ = smoothedSize_ == sizeTarget;
      const double scale = unit_ * smoothedSize_;

      lfoPhase_ += lfoStep1;
      if (lfoPhase_ > 2.0 * kPi) lfoPhase_ -= 2.0 * kPi;
      lfoPhase2_ += lfoStep2;
      if (lfoPhase2_ > 2.0 * kPi) lfoPhase2_ -= 2.0 * kPi;
      const double mod1A = kModDepth * scale * std::sin(lfoPhase_);
      const double mod1B = kModDepth * scale * std::cos(lfoPhase_);
      const double mod2A = kModDepth2 * scale * std::sin(lfoPhase2_);
      const double mod2B = -kModDepth2 * scale * std::cos(lfoPhase2_);

      // 120 Hz pre-wet TPT high-pass keeps palm-muted fundamentals out of Room & Plate.
      const float hpL = tptHighPass(left[i], inHpStateL_, inHpG, inHpK);
      const float hpR = tptHighPass(right[i], inHpStateR_, inHpG, inHpK);

      // 1. True-stereo Room early-reflection cluster (decoupled from bypassed Plate).
      float roomWetL = 0.0f, roomWetR = 0.0f;
      if (roomTarget > 0.0f || smoothedRoom_ > 0.0f) {
        roomPreL_.write(hpL);
        roomPreR_.write(hpR);
        const float rInL = roomPreL_.read(predelayInt);
        const float rInR = roomPreR_.read(predelayInt);
        float dL = fixedAllpass(roomApL_[0], rInL, roomApDelayL_[0], 0.42f);
        dL = fixedAllpass(roomApL_[1], dL, roomApDelayL_[1], -0.38f);
        float dR = fixedAllpass(roomApR_[0], rInR, roomApDelayR_[0], 0.42f);
        dR = fixedAllpass(roomApR_[1], dR, roomApDelayR_[1], -0.38f);
        roomEarlyL_.write(dL);
        roomEarlyR_.write(dR);

        float directL = 0.0f, directR = 0.0f;
        float crossFromR = 0.0f, crossFromL = 0.0f;
        for (size_t t = 0; t < kRoomTaps; ++t) {
          const float tL = roomEarlyL_.read(roomTapL_[t]);
          const float tR = roomEarlyR_.read(roomTapR_[t]);
          directL += kRoomGainL[t] * tL;
          directR += kRoomGainR[t] * tR;
          // Opposite-wall lateral reflections preserve stereo cab placement while adding 3D space.
          if ((t & 1u) == 1u) {
            crossFromR += kRoomGainR[t] * tR;
            crossFromL += kRoomGainL[t] * tL;
          }
        }
        const float rawRoomL = directL + 0.30f * crossFromR;
        const float rawRoomR = directR + 0.30f * crossFromL;
        roomLpL_ += (rawRoomL - roomLpL_) * roomAirCoeff;
        roomLpR_ += (rawRoomR - roomLpR_) * roomAirCoeff;
        roomWetL = 0.32f * smoothedRoom_ * roomLpL_;
        roomWetR = 0.32f * smoothedRoom_ * roomLpR_;
      }

      // 2. Quad-LFO Dattorro Plate tank.
      float plateWetL = 0.0f, plateWetR = 0.0f;
      if (plateActive) {
        const float input = 0.5f * (hpL + hpR);
        predelay_.write(input);
        const float pre = predelay_.read(predelayInt);
        bandwidth_ += (pre - bandwidth_) * bandwidthCoeff;
        float v = bandwidth_;
        v = allpass(inputAp_[0], v, kInputAp[0] * scale, 0.75f);
        v = allpass(inputAp_[1], v, kInputAp[1] * scale, 0.75f);
        v = allpass(inputAp_[2], v, kInputAp[2] * scale, 0.625f);
        v = allpass(inputAp_[3], v, kInputAp[3] * scale, 0.625f);

        const float inL = v + decay * tankOut_[1];
        const float inR = v + decay * tankOut_[0];
        float a = modulatedAllpassKaiser(tankAp1_[0], inL, 672.0 * scale + mod1A, -0.7f);
        tankDelay1_[0].write(a);
        damp_[0] += (tap(tankDelay1_[0], 4453.0 * scale) - damp_[0]) * dampCoeff;
        const float loop0 = tptHighPass(damp_[0] * decay, tankHpState_[0], tankHpG, tankHpK);
        a = modulatedAllpassKaiser(tankAp2_[0], loop0, 1800.0 * scale + mod2A, 0.5f);
        tankDelay2_[0].write(a);

        float b = modulatedAllpassKaiser(tankAp1_[1], inR, 908.0 * scale + mod1B, -0.7f);
        tankDelay1_[1].write(b);
        damp_[1] += (tap(tankDelay1_[1], 4217.0 * scale) - damp_[1]) * dampCoeff;
        const float loop1 = tptHighPass(damp_[1] * decay, tankHpState_[1], tankHpG, tankHpK);
        b = modulatedAllpassKaiser(tankAp2_[1], loop1, 2656.0 * scale + mod2B, 0.5f);
        tankDelay2_[1].write(b);

        tankOut_[0] = tap(tankDelay2_[0], 3720.0 * scale);
        tankOut_[1] = tap(tankDelay2_[1], 3163.0 * scale);

        const float tankL = 0.6f * (tap(tankDelay1_[1], 266.0 * scale) +
                                    tap(tankDelay1_[1], 2974.0 * scale) -
                                    tap(tankAp2_[1], 1913.0 * scale) +
                                    tap(tankDelay2_[1], 1996.0 * scale) -
                                    tap(tankDelay1_[0], 1990.0 * scale) -
                                    tap(tankAp2_[0], 187.0 * scale) -
                                    tap(tankDelay2_[0], 1066.0 * scale));
        const float tankR = 0.6f * (tap(tankDelay1_[0], 353.0 * scale) +
                                    tap(tankDelay1_[0], 3627.0 * scale) -
                                    tap(tankAp2_[0], 1228.0 * scale) +
                                    tap(tankDelay2_[0], 2673.0 * scale) -
                                    tap(tankDelay1_[1], 2111.0 * scale) -
                                    tap(tankAp2_[1], 335.0 * scale) -
                                    tap(tankDelay2_[1], 121.0 * scale));
        plateWetL = smoothedMix_ * tankL;
        plateWetR = smoothedMix_ * tankR;
      }

      left[i] += roomWetL + plateWetL;
      right[i] += roomWetR + plateWetR;
    }
  }

 private:
  static constexpr double kPi = 3.14159265358979323846;
  static constexpr double kMaxSize = 1.4;
  static constexpr double kModDepth = 12.0;
  static constexpr double kModDepth2 = 9.0;
  static constexpr double kInputAp[4] = {142.0, 107.0, 379.0, 277.0};
  static constexpr double kEarlyMsL[5] = {11.3, 19.7, 27.1, 34.9, 41.3};
  static constexpr double kEarlyMsR[5] = {13.1, 17.3, 29.9, 37.7, 44.9};
  static constexpr float kEarlyGainL[5] = {0.90f, -0.70f, 0.55f, -0.40f, 0.30f};
  static constexpr float kEarlyGainR[5] = {0.85f, 0.75f, -0.50f, 0.45f, -0.28f};

  static constexpr size_t kRoomTaps = 10;
  static constexpr double kRoomApMsL[2] = {2.3, 5.1};
  static constexpr double kRoomApMsR[2] = {2.9, 5.9};
  static constexpr double kRoomMsL[kRoomTaps] = {
      4.3, 7.9, 11.7, 15.3, 19.9, 24.1, 28.7, 33.1, 37.9, 41.3};
  static constexpr double kRoomMsR[kRoomTaps] = {
      5.1, 8.7, 12.9, 16.7, 21.1, 25.7, 29.9, 34.7, 38.9, 42.7};
  static constexpr float kRoomGainL[kRoomTaps] = {
      0.62f, -0.51f, 0.44f, -0.38f, 0.33f, -0.28f, 0.24f, -0.20f, 0.16f, -0.13f};
  static constexpr float kRoomGainR[kRoomTaps] = {
      0.60f, 0.49f, -0.43f, 0.37f, -0.32f, 0.27f, -0.23f, 0.19f, -0.15f, 0.12f};

  static size_t sized(double base, double scale) {
    return static_cast<size_t>(std::ceil(base * scale)) + 8;
  }
  static float clamp01(float x) { return std::max(0.0f, std::min(1.0f, x)); }
  static float tptHighPass(float x, float& state, float g, float inv1PlusG) noexcept {
    const float hp = (x - state) * inv1PlusG;
    const float v = hp * g;
    state = v + state + v;  // state_new = lp + v = state + 2*v
    return hp;
  }
  // A fixed tap reads a whole sample once Size settles: an interpolated read
  // inside the tank loses treble on every pass, beyond what Damping asks.
  // While Size glides, the tap interpolates so the glide stays smooth.
  float tap(const DelayLine& line, double delay) const {
    return settled_ ? line.read(static_cast<size_t>(delay + 0.5)) : line.readSinc8(delay);
  }
  float allpass(DelayLine& line, float x, double delay, float g) const {
    const float out = tap(line, delay);
    const float v = x - g * out;
    line.write(v);
    return out + g * v;
  }
  static float fixedAllpass(DelayLine& line, float x, size_t delay, float g) {
    const float out = line.read(delay);
    const float v = x - g * out;
    line.write(v);
    return out + g * v;
  }
  static float modulatedAllpassSinc8(DelayLine& line, float x, double delay, float g) {
    const float out = line.readSinc8(delay);
    const float v = x - g * out;
    line.write(v);
    return out + g * v;
  }
  static float modulatedAllpassKaiser(DelayLine& line, float x, double delay, float g) {
    const float out = line.readAlign(delay);
    const float v = x - g * out;
    line.write(v);
    return out + g * v;
  }

  double rate_ = 48000.0;
  double unit_ = 1.0;
  DelayLine predelay_;
  DelayLine roomPreL_, roomPreR_;
  DelayLine inputAp_[4];
  DelayLine early_;
  DelayLine roomApL_[2], roomApR_[2];
  DelayLine roomEarlyL_, roomEarlyR_;
  size_t roomApDelayL_[2] = {1, 1};
  size_t roomApDelayR_[2] = {1, 1};
  size_t roomTapL_[kRoomTaps] = {};
  size_t roomTapR_[kRoomTaps] = {};
  DelayLine tankAp1_[2], tankDelay1_[2], tankAp2_[2], tankDelay2_[2];
  float tankOut_[2] = {0.0f, 0.0f};
  float damp_[2] = {0.0f, 0.0f};
  float tankHpState_[2] = {0.0f, 0.0f};
  float inHpStateL_ = 0.0f, inHpStateR_ = 0.0f;
  float bandwidth_ = 0.0f;
  float earlyLpL_ = 0.0f, earlyLpR_ = 0.0f;
  float roomLpL_ = 0.0f, roomLpR_ = 0.0f;
  double lfoPhase_ = 0.0;
  double lfoPhase2_ = 0.7;
  float smoothedRoom_ = 0.0f, smoothedMix_ = 0.0f, smoothedSize_ = -1.0f;
  bool settled_ = false;
  bool cleared_ = true;
  bool lastEnhanced_ = true;
};

}  // namespace NAMRig
