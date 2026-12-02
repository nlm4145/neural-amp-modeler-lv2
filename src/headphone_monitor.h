#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "space_fx.h"

namespace NAMRig {

// Hardware-monitoring headphone spatializer & speaker-in-a-room compensator.
//
// Runs strictly on the standalone monitoring output (after WAV recording and
// Riff Recorder taps) so presets and exported recordings stay 100% speaker-flat
// while headphone players hear the natural projection, boundary thump, and
// smooth top-end of active studio monitors in an acoustic room:
//   1. Mid-invariant binaural crossfeed (265..310 us Kaiser ITD + 1.65..1.85 kHz
//      TPT head-shadow) — un-glues hard-panned stereo without comb-filtering
//      mono (L == R) guitar mids.
//   2. Asymmetric Haas control-room early reflections (1.9..16.9 ms, 2-pole
//      145 Hz high-passed, 4.5..5.2 kHz air-damped) — lowers interaural
//      coherence from 1.00 to ~0.90 within the <20 ms precedence window so mono
//      and stereo cabs project in front of the listener with zero reverb tail.
//   3. Open-back dipole & room-boundary EQ compensation — restores 60-95 Hz
//      speaker-boundary palm-mute knock while relaxing 3.65 kHz ear-canal /
//      close-mic glare and >6.8 kHz off-axis room air absorption.
class HeadphoneMonitor {
 public:
  enum Mode : int {
    kOff = 0,               // Active Speakers (bit-exact passthrough)
    kOpenBackNearfield = 1, // Open-Back — Studio Nearfields (±30 deg control room)
    kOpenBackAmpInRoom = 2, // Open-Back — Amp in the Room (live wood tracking room)
    kClosedBackIem = 3,     // Closed-Back / IEMs (crossfeed + Haas + de-glare, flat sub)
    kModeCount = 4
  };

  static int clampMode(int mode) noexcept {
    return std::clamp(mode, static_cast<int>(kOff), static_cast<int>(kModeCount - 1));
  }

  static const char* modeTitle(int mode) noexcept {
    switch (clampMode(mode)) {
      case kOpenBackNearfield: return "Open-Back — Studio Nearfields";
      case kOpenBackAmpInRoom: return "Open-Back — Amp in the Room";
      case kClosedBackIem:     return "Closed-Back / IEMs";
      case kOff:
      default:                 return "Off (Active Speakers)";
    }
  }

  static const char* modeShortBadge(int mode) noexcept {
    switch (clampMode(mode)) {
      case kOpenBackNearfield: return "Nearfields";
      case kOpenBackAmpInRoom: return "Amp in Room";
      case kClosedBackIem:     return "Closed / IEM";
      case kOff:
      default:                 return "Off";
    }
  }

  void initialize(double sampleRate) noexcept {
    rate_ = std::isfinite(sampleRate) ? std::max(8000.0, sampleRate) : 48000.0;
    sideDelay_.allocate(static_cast<size_t>(std::ceil(rate_ * 0.004)) + 64);
    diffApL_.allocate(static_cast<size_t>(std::ceil(rate_ * 0.004)) + 16);
    diffApR_.allocate(static_cast<size_t>(std::ceil(rate_ * 0.004)) + 16);
    haasL_.allocate(static_cast<size_t>(std::ceil(rate_ * 0.030)) + 32);
    haasR_.allocate(static_cast<size_t>(std::ceil(rate_ * 0.030)) + 32);

    diffDelayL_ = std::max<size_t>(1, static_cast<size_t>(std::lround(rate_ * 0.00113)));
    diffDelayR_ = std::max<size_t>(1, static_cast<size_t>(std::lround(rate_ * 0.00149)));
    wetStepCoeff_ = 1.0 - std::exp(-1.0 / (rate_ * 0.0065));
    chunkSmoothCoeff_ = 1.0 - std::exp(-static_cast<double>(kChunk) / (rate_ * 0.012));

    const double gHp = std::tan(kPi * std::min(145.0, 0.25 * rate_) / rate_);
    roomHpK_ = gHp / (1.0 + gHp);
    reset();
  }

  void reset() noexcept {
    sideDelay_.clear();
    diffApL_.clear();
    diffApR_.clear();
    haasL_.clear();
    haasR_.clear();
    headLpState_ = 0.0;
    roomHp1L_ = roomHp2L_ = roomHp1R_ = roomHp2R_ = 0.0;
    roomAirLpL_ = roomAirLpR_ = 0.0;
    for (auto& ch : eq_) {
      for (auto& bq : ch) bq.reset();
    }
    wetMix_ = 0.0;
    activePrimed_ = false;
  }

  void setMode(int mode) noexcept {
    targetMode_.store(clampMode(mode), std::memory_order_relaxed);
  }

  int mode() const noexcept {
    return targetMode_.load(std::memory_order_relaxed);
  }

  bool isActiveOrFading() const noexcept {
    return mode() != kOff || wetMix_ > 0.0;
  }

  void process(float* left, float* right, uint32_t count) noexcept {
    if (!left || !right || count == 0) return;
    if (rate_ <= 0.0) initialize(48000.0);

    const int reqMode = targetMode_.load(std::memory_order_relaxed);
    const double wetTarget = (reqMode == kOff) ? 0.0 : 1.0;
    if (wetTarget == 0.0 && wetMix_ <= 0.0) {
      if (activePrimed_) reset();
      return;
    }

    if (reqMode != kOff) {
      lastActiveMode_ = reqMode;
    }
    const Spec& targetSpec = specForMode(lastActiveMode_);
    if (!activePrimed_) {
      cur_ = targetSpec;
      updateDerivedCoefficients();
      activePrimed_ = true;
    }

    for (uint32_t start = 0; start < count; start += kChunk) {
      const uint32_t n = std::min<uint32_t>(kChunk, count - start);
      if (glideSpec(cur_, targetSpec, chunkSmoothCoeff_)) {
        updateDerivedCoefficients();
      }

      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t idx = start + i;
        const double dryL = std::isfinite(left[idx]) ? left[idx] : 0.0;
        const double dryR = std::isfinite(right[idx]) ? right[idx] : 0.0;

        wetMix_ += (wetTarget - wetMix_) * wetStepCoeff_;
        if (std::fabs(wetTarget - wetMix_) < 1.0e-4) wetMix_ = wetTarget;

        // 1. Mid-invariant binaural speaker crossfeed (comb-free on mono M).
        const double mid = 0.5 * (dryL + dryR);
        const double side = 0.5 * (dryL - dryR);
        sideDelay_.write(static_cast<float>(side));
        const double delayedSide = sideDelay_.readAlign(itdSamples_);
        const double vHead = (delayedSide - headLpState_) * headShadowK_;
        const double headSide = vHead + headLpState_;
        headLpState_ = headSide + vHead;

        double sigL = mid + side - cur_.xfeedGain * headSide;
        double sigR = mid - side + cur_.xfeedGain * headSide;

        // 2. Lateral-dominant Haas control-room micro-reflections (< 17 ms fusion):
        //    decorrelates L/R ears (IACC ~0.90) while suppressing Mid comb notches.
        const double hpL = tptHp2(sigL, roomHp1L_, roomHp2L_, roomHpK_);
        const double hpR = tptHp2(sigR, roomHp1R_, roomHp2R_, roomHpK_);
        const float diffL = fixedAllpass(diffApL_, static_cast<float>(hpL), diffDelayL_, 0.30f);
        const float diffR = fixedAllpass(diffApR_, static_cast<float>(hpR), diffDelayR_, -0.30f);
        haasL_.write(diffL);
        haasR_.write(diffR);

        double refL = 0.0, refR = 0.0;
        for (size_t t = 0; t < kNumTaps; ++t) {
          refL += kTapGainL[t] * readLinear(haasL_, tapSamplesL_[t]);
          refR += kTapGainR[t] * readLinear(haasR_, tapSamplesR_[t]);
        }
        const double vAirL = (refL - roomAirLpL_) * roomAirK_;
        const double lpAirL = vAirL + roomAirLpL_;
        roomAirLpL_ = lpAirL + vAirL;
        const double vAirR = (refR - roomAirLpR_) * roomAirK_;
        const double lpAirR = vAirR + roomAirLpR_;
        roomAirLpR_ = lpAirR + vAirR;

        // Lateral wall reflections arrive mostly anti-correlated across the head
        // (85% Side, 25% Mid), preventing hollow desk-comb coloration on guitar mids.
        const double refMid = 0.5 * (lpAirL + lpAirR);
        const double refSide = 0.5 * (lpAirL - lpAirR);
        sigL += cur_.roomWet * (0.25 * refMid + 1.15 * refSide);
        sigR += cur_.roomWet * (0.25 * refMid - 1.15 * refSide);

        // 3. Boundary bass restoration, low-mid pocket, concha de-glare & room air tilt.
        for (size_t b = 0; b < kNumBiquads; ++b) {
          sigL = eq_[0][b].process(sigL);
          sigR = eq_[1][b].process(sigR);
        }
        sigL *= makeupLin_;
        sigR *= makeupLin_;

        left[idx] = static_cast<float>(dryL + wetMix_ * (sigL - dryL));
        right[idx] = static_cast<float>(dryR + wetMix_ * (sigR - dryR));
      }
    }

    if (wetTarget == 0.0 && wetMix_ <= 0.0) {
      reset();
    }
  }

 private:
  static constexpr uint32_t kChunk = 32;
  static constexpr size_t kNumTaps = 6;
  static constexpr size_t kNumBiquads = 5;
  static constexpr double kPi = 3.14159265358979323846;

  static constexpr std::array<double, kNumTaps> kTapBaseMsL = {
      1.87, 3.41, 5.17, 7.23, 9.47, 11.63};
  static constexpr std::array<double, kNumTaps> kTapBaseMsR = {
      2.13, 3.89, 5.71, 7.87, 10.19, 12.41};
  static constexpr std::array<double, kNumTaps> kTapGainL = {
      0.46, -0.34, 0.28, 0.22, -0.17, 0.13};
  static constexpr std::array<double, kNumTaps> kTapGainR = {
      0.44, 0.35, -0.27, 0.23, -0.18, -0.12};

  struct Spec {
    double itdSeconds;
    double xfeedGain;
    double headShadowHz;
    double roomScale;
    double roomAirHz;
    double roomWet;
    double lowShelfDb;
    double mudDipDb;
    double bodyDb;
    double deGlareDb;
    double airTiltDb;
    double makeupDb;
  };

  struct Biquad {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;
    double process(double x) noexcept {
      const double y = b0 * x + z1;
      z1 = b1 * x - a1 * y + z2;
      z2 = b2 * x - a2 * y;
      return y;
    }
    void reset() noexcept { z1 = z2 = 0.0; }
  };

  static const Spec& specForMode(int mode) noexcept {
    static constexpr Spec kNearfield = {
        0.000265, 0.50, 1850.0, 1.00, 5200.0, 0.21,
        +2.80, -0.65, +0.45, -1.55, -1.75, -0.35};
    static constexpr Spec kAmpInRoom = {
        0.000310, 0.58, 1650.0, 1.36, 4500.0, 0.30,
        +3.40, -0.85, +0.75, -1.95, -2.35, -0.55};
    static constexpr Spec kClosedIem = {
        0.000265, 0.52, 1850.0, 1.00, 5200.0, 0.22,
        +0.40, -0.90, +0.35, -1.85, -1.50, +0.25};
    switch (clampMode(mode)) {
      case kOpenBackAmpInRoom: return kAmpInRoom;
      case kClosedBackIem:     return kClosedIem;
      case kOpenBackNearfield:
      default:                 return kNearfield;
    }
  }

  static bool glideField(double& cur, double target, double coeff, double eps) noexcept {
    if (cur == target) return false;
    cur += (target - cur) * coeff;
    if (std::fabs(target - cur) < eps) cur = target;
    return true;
  }

  static bool glideSpec(Spec& c, const Spec& t, double k) noexcept {
    bool moved = false;
    moved |= glideField(c.itdSeconds,   t.itdSeconds,   k, 1.0e-7);
    moved |= glideField(c.xfeedGain,    t.xfeedGain,    k, 1.0e-4);
    moved |= glideField(c.headShadowHz, t.headShadowHz, k, 0.5);
    moved |= glideField(c.roomScale,    t.roomScale,    k, 1.0e-4);
    moved |= glideField(c.roomAirHz,    t.roomAirHz,    k, 1.0);
    moved |= glideField(c.roomWet,      t.roomWet,      k, 1.0e-4);
    moved |= glideField(c.lowShelfDb,   t.lowShelfDb,   k, 1.0e-3);
    moved |= glideField(c.mudDipDb,     t.mudDipDb,     k, 1.0e-3);
    moved |= glideField(c.bodyDb,       t.bodyDb,       k, 1.0e-3);
    moved |= glideField(c.deGlareDb,    t.deGlareDb,    k, 1.0e-3);
    moved |= glideField(c.airTiltDb,    t.airTiltDb,    k, 1.0e-3);
    moved |= glideField(c.makeupDb,     t.makeupDb,     k, 1.0e-3);
    return moved;
  }

  static double tptHp2(double x, double& ic1, double& ic2, double k) noexcept {
    const double v1 = (x - ic1) * k;
    const double lp1 = v1 + ic1;
    ic1 = lp1 + v1;
    const double hp1 = x - lp1;
    const double v2 = (hp1 - ic2) * k;
    const double lp2 = v2 + ic2;
    ic2 = lp2 + v2;
    return hp1 - lp2;
  }

  static float fixedAllpass(DelayLine& d, float x, size_t samples, float g) noexcept {
    const float delayed = d.read(samples);
    const float v = x + g * delayed;
    d.write(v);
    return delayed - g * v;
  }

  static double readLinear(const DelayLine& d, double delaySamples) noexcept {
    const double clamped = std::max(0.0, delaySamples);
    const size_t i0 = static_cast<size_t>(clamped);
    const double frac = clamped - static_cast<double>(i0);
    return (1.0 - frac) * static_cast<double>(d.read(i0)) +
           frac * static_cast<double>(d.read(i0 + 1));
  }

  static void setPeaking(Biquad& f, double hz, double gainDb, double q, double rate) noexcept {
    if (std::fabs(gainDb) < 1.0e-5) {
      f.b0 = 1.0; f.b1 = f.b2 = f.a1 = f.a2 = 0.0;
      return;
    }
    const double clampedHz = std::min(hz, 0.44 * rate);
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * clampedHz / rate;
    const double c = std::cos(w0), s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double a0 = 1.0 + alpha / A;
    f.b0 = (1.0 + alpha * A) / a0;
    f.b1 = (-2.0 * c) / a0;
    f.b2 = (1.0 - alpha * A) / a0;
    f.a1 = f.b1;
    f.a2 = (1.0 - alpha / A) / a0;
  }

  static void setShelf(Biquad& f, double hz, double gainDb, double q,
                       double rate, bool high) noexcept {
    if (std::fabs(gainDb) < 1.0e-5) {
      f.b0 = 1.0; f.b1 = f.b2 = f.a1 = f.a2 = 0.0;
      return;
    }
    const double clampedHz = std::min(hz, 0.44 * rate);
    const double A = std::pow(10.0, gainDb / 40.0);
    const double w0 = 2.0 * kPi * clampedHz / rate;
    const double c = std::cos(w0), s = std::sin(w0);
    const double alpha = s / (2.0 * q);
    const double sqA = 2.0 * std::sqrt(A) * alpha;
    double b0, b1, b2, a0, a1, a2;
    if (high) {
      b0 = A * ((A + 1.0) + (A - 1.0) * c + sqA);
      b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * c);
      b2 = A * ((A + 1.0) + (A - 1.0) * c - sqA);
      a0 = (A + 1.0) - (A - 1.0) * c + sqA;
      a1 = 2.0 * ((A - 1.0) - (A + 1.0) * c);
      a2 = (A + 1.0) - (A - 1.0) * c - sqA;
    } else {
      b0 = A * ((A + 1.0) - (A - 1.0) * c + sqA);
      b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * c);
      b2 = A * ((A + 1.0) - (A - 1.0) * c - sqA);
      a0 = (A + 1.0) + (A - 1.0) * c + sqA;
      a1 = -2.0 * ((A - 1.0) + (A + 1.0) * c);
      a2 = (A + 1.0) + (A - 1.0) * c - sqA;
    }
    f.b0 = b0 / a0;
    f.b1 = b1 / a0;
    f.b2 = b2 / a0;
    f.a1 = a1 / a0;
    f.a2 = a2 / a0;
  }

  void updateDerivedCoefficients() noexcept {
    itdSamples_ = std::max(0.0, cur_.itdSeconds * rate_);
    const double gHead = std::tan(kPi * std::min(cur_.headShadowHz, 0.42 * rate_) / rate_);
    headShadowK_ = gHead / (1.0 + gHead);
    const double gAir = std::tan(kPi * std::min(cur_.roomAirHz, 0.42 * rate_) / rate_);
    roomAirK_ = gAir / (1.0 + gAir);

    for (size_t t = 0; t < kNumTaps; ++t) {
      tapSamplesL_[t] = kTapBaseMsL[t] * 0.001 * cur_.roomScale * rate_;
      tapSamplesR_[t] = kTapBaseMsR[t] * 0.001 * cur_.roomScale * rate_;
    }

    Biquad lowS, mudP, bodyP, glareP, airS;
    setShelf(lowS, 92.0, cur_.lowShelfDb, 0.76, rate_, false);
    setPeaking(mudP, 215.0, cur_.mudDipDb, 1.25, rate_);
    setPeaking(bodyP, 430.0, cur_.bodyDb, 1.05, rate_);
    setPeaking(glareP, 3650.0, cur_.deGlareDb, 1.65, rate_);
    setShelf(airS, 6800.0, cur_.airTiltDb, 0.70710678, rate_, true);

    const Biquad refs[kNumBiquads] = {lowS, mudP, bodyP, glareP, airS};
    for (size_t ch = 0; ch < 2; ++ch) {
      for (size_t b = 0; b < kNumBiquads; ++b) {
        eq_[ch][b].b0 = refs[b].b0;
        eq_[ch][b].b1 = refs[b].b1;
        eq_[ch][b].b2 = refs[b].b2;
        eq_[ch][b].a1 = refs[b].a1;
        eq_[ch][b].a2 = refs[b].a2;
      }
    }
    makeupLin_ = std::pow(10.0, cur_.makeupDb / 20.0);
  }

  std::atomic<int> targetMode_{kOff};
  int lastActiveMode_ = kOpenBackNearfield;
  bool activePrimed_ = false;
  double rate_ = 0.0;
  double wetMix_ = 0.0;
  double wetStepCoeff_ = 0.001;
  double chunkSmoothCoeff_ = 0.04;

  Spec cur_{};
  double itdSamples_ = 12.0;
  double headShadowK_ = 0.1;
  double roomHpK_ = 0.01;
  double roomAirK_ = 0.25;
  double makeupLin_ = 1.0;
  std::array<double, kNumTaps> tapSamplesL_{};
  std::array<double, kNumTaps> tapSamplesR_{};
  size_t diffDelayL_ = 54;
  size_t diffDelayR_ = 72;

  DelayLine sideDelay_;
  DelayLine diffApL_, diffApR_;
  DelayLine haasL_, haasR_;
  double headLpState_ = 0.0;
  double roomHp1L_ = 0.0, roomHp2L_ = 0.0;
  double roomHp1R_ = 0.0, roomHp2R_ = 0.0;
  double roomAirLpL_ = 0.0, roomAirLpR_ = 0.0;
  std::array<std::array<Biquad, kNumBiquads>, 2> eq_{};
};

}  // namespace NAMRig
