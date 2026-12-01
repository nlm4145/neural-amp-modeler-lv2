#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "amp_engine_mode.h"

namespace NAMRig {

// Tube Screamer-style overdrive at the front of Pre-Amp Tonal Sculpt, ahead of
// Amp Drive, like a pedal in front of the amp. It runs in the amp's True
// domain, so the clipper is oversampled with the capture.
//
// The TS9 gain stage is a non-inverting op-amp with a diode pair across its
// feedback network. The clean input reaches the output at unity, and only the
// feedback branch clips:
//
//   y = tone(x + clip(g * bp(x))) * level
//
// bp is the 720 Hz high-pass (4.7k / 47n) and the feedback-cap low-pass
// (51p across 51k + Drive), g = (51k + Drive) / 4.7k. Bass never reaches the
// clipper, which is why a TS tightens the amp and keeps the pick attack.
// Tone is a 6 dB/oct treble roll-off swept 700 Hz..8.4 kHz, Level a dB trim.
// Bypassed when the Pre-Amp Boost card is toggled off. At Drive 0%, it operates
// as a distortionless clean boost through Tone and Level; higher Drive settings
// add the selected diode saturation. Clean / No Diodes keeps the feedback branch
// linear at every Drive setting, with Tight, Tone and Level still active.
class Overdrive {
 public:
  enum class Voicing : int {
    ClassicTS = 0,   // Symmetric silicon (TS808 / TS9)
    Asymmetric = 1,  // Asymmetric silicon (Boss SD-1 style: 2 diodes pos, 1 diode neg, even harmonics)
    LedTurbo = 2,    // Red LEDs (Turbo / Guv'nor style: high headroom, open crunch)
    Germanium = 3,   // Germanium diodes (vintage soft saturation, low threshold, warm compression)
    Clean = 4,       // Linear feedback branch, without diode clipping or self-bias
    Count = 5
  };

  static constexpr float kToneDefault = 50.0f;
  static constexpr float kTightDefault = 720.0f;
  static constexpr float kTightMinHz = 100.0f;
  static constexpr float kTightMaxHz = 1500.0f;
  static constexpr float kVoicingDefault = 0.0f;
  static constexpr float kLevelMinDb = -12.0f;
  static constexpr float kLevelMaxDb = 12.0f;

  // Builds the diode integral tables on the host thread.
  Overdrive() noexcept {
    ledIntegral();
    germaniumIntegral();
  }

  void reset() noexcept {
    bass_ = lp_ = tone_ = bias_ = 0.0;
    odDcIn_ = odDcOut_ = 0.0;
    smoothOn_ = smoothDrive_ = smoothTone_ = smoothLevel_ = 0.0f;
    smoothTight_ = kTightDefault;
    currentVoicing_ = targetVoicing_ = 0;
    voicingFade_ = 1.0f;
    primed_ = false;
    for (ClipSlot& slot : clipSlots_) slot.valid = false;
  }

  bool active() const noexcept { return smoothOn_ > 0.0f; }

  bool isPureClean() const noexcept {
    return currentVoicing_ == static_cast<int>(Voicing::Clean) &&
           targetVoicing_ == static_cast<int>(Voicing::Clean) &&
           voicingFade_ >= 1.0f;
  }

  // Dynamic self-biasing drift voltage across the feedback capacitor network (V).
  // Settles dynamically during pick attack with ~25 ms time constant.
  double dynamicBias() const noexcept { return bias_; }

  void process(float* samples, size_t count, double rate, float driveAmount,
               float toneAmount, float levelDb, bool enabled) noexcept {
    process(samples, count, rate, driveAmount, toneAmount, levelDb, kTightDefault, 0.0f, enabled);
  }

  void process(float* samples, size_t count, double rate, float driveAmount,
               float toneAmount, float levelDb, float tightHz, bool enabled) noexcept {
    process(samples, count, rate, driveAmount, toneAmount, levelDb, tightHz, 0.0f, enabled);
  }

  void process(float* samples, size_t count, double rate, float driveAmount,
               float toneAmount, float levelDb, float tightHz = kTightDefault,
               float voicingMode = 0.0f, bool enabled = true,
               bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeAnalogStages)) noexcept {
    const float onTarget = enabled ? 1.0f : 0.0f;
    if (onTarget == 0.0f && smoothOn_ <= 0.0f) {
      reset();
      return;
    }
    const float driveTarget = std::isfinite(driveAmount)
        ? std::clamp(driveAmount * 0.01f, 0.0f, 1.0f) : 0.0f;
    const float toneTarget = std::isfinite(toneAmount)
        ? std::clamp(toneAmount * 0.01f, 0.0f, 1.0f) : kToneDefault * 0.01f;
    const float levelTarget = std::isfinite(levelDb)
        ? std::clamp(levelDb, kLevelMinDb, kLevelMaxDb) : 0.0f;
    const float tightTarget = std::isfinite(tightHz)
        ? std::clamp(tightHz, kTightMinHz, kTightMaxHz) : kTightDefault;
    const int newTargetVoicing = std::isfinite(voicingMode)
        ? std::clamp(static_cast<int>(voicingMode + 0.5f), 0, static_cast<int>(Voicing::Count) - 1) : 0;
    if (!primed_) {
      // Engaging starts from the current settings and fades in via smoothOn_.
      smoothDrive_ = driveTarget;
      smoothTone_ = toneTarget;
      smoothLevel_ = levelTarget;
      smoothTight_ = tightTarget;
      currentVoicing_ = targetVoicing_ = newTargetVoicing;
      voicingFade_ = 1.0f;
      primed_ = true;
    } else if (newTargetVoicing != targetVoicing_) {
      if (voicingFade_ >= 1.0f) {
        currentVoicing_ = targetVoicing_;
        voicingFade_ = 0.0f;
      }
      targetVoicing_ = newTargetVoicing;
    }
    const double safeRate = std::max(1.0, rate);
    const float fullSmooth = 1.0f - static_cast<float>(
        std::exp(-static_cast<double>(kChunk) / (safeRate * 0.010)));
    const float fadeStep = static_cast<float>(1.0 / (safeRate * 0.010));
    // Dynamic bias drift tracking: tau = 25 ms virtual-ground sag / feedback cap memory
    const double biasK = 1.0 - std::exp(-1.0 / (safeRate * 0.025));
    const double odDcR = std::exp(-2.0 * kPi * 7.0 / safeRate);
    const bool antialias = enhanced ? (safeRate >= 44100.0) : (safeRate >= kAntialiasMinRate);
    if (!antialias)
      for (ClipSlot& slot : clipSlots_) slot.valid = false;
    float cachedDrive = -1.0f, cachedTight = -1.0f, cachedTone = -1.0f, cachedLevel = -999.0f;
    double g = 0.0, hpK = 0.0, lpK = 0.0, toneK = 0.0, level = 1.0;

    for (size_t start = 0; start < count; start += kChunk) {
      const size_t n = std::min(kChunk, count - start);
      const float smooth = (n == kChunk) ? fullSmooth : (1.0f - static_cast<float>(
          std::exp(-static_cast<double>(n) / (safeRate * 0.010))));
      const float onStart = smoothOn_;
      glide(smoothOn_, onTarget, smooth);
      glide(smoothDrive_, driveTarget, smooth);
      glide(smoothTight_, tightTarget, smooth);
      glide(smoothTone_, toneTarget, smooth);
      glide(smoothLevel_, levelTarget, smooth);

      if (smoothDrive_ != cachedDrive) {
        g = branchGain(smoothDrive_);
        lpK = enhanced ? tptOnePole(feedbackLowPassHz(smoothDrive_), safeRate)
                       : onePole(std::min(feedbackLowPassHz(smoothDrive_), 0.45 * safeRate), rate);
        cachedDrive = smoothDrive_;
      }
      if (smoothTight_ != cachedTight) {
        hpK = enhanced ? tptOnePole(smoothTight_, safeRate) : onePole(smoothTight_, rate);
        cachedTight = smoothTight_;
      }
      if (smoothTone_ != cachedTone) {
        toneK = enhanced ? tptOnePole(toneHz(smoothTone_), safeRate)
                         : onePole(std::min(toneHz(smoothTone_), 0.45 * safeRate), rate);
        cachedTone = smoothTone_;
      }
      if (smoothLevel_ != cachedLevel) {
        level = std::pow(10.0, smoothLevel_ / 20.0);
        cachedLevel = smoothLevel_;
      }
      // Ramp the engage fade per sample so it never zippers.
      double on = onStart;
      const double onStep = (static_cast<double>(smoothOn_) - onStart) / static_cast<double>(n);
      float* s = samples + start;
      for (size_t i = 0; i < n; ++i) {
        on += onStep;
        const double x = s[i];
        double bandPassed = 0.0;
        if (enhanced) {
          const double vHp = (x - bass_) * hpK;
          const double low = vHp + bass_;
          bass_ = low + vHp;
          const double hpOut = x - low;
          const double vLp = (hpOut - lp_) * lpK;
          bandPassed = vLp + lp_;
          lp_ = bandPassed + vLp;
        } else {
          bass_ += hpK * (x - bass_);
          lp_ += lpK * ((x - bass_) - lp_);
          bandPassed = lp_;
        }
        // Clipper input is modulated by dynamic bias drift
        const double u = g * bandPassed - bias_;
        const bool currentClean = currentVoicing_ == static_cast<int>(Voicing::Clean);
        double clipped = shape(currentClean ? g * bandPassed : u, currentVoicing_, 0, antialias, enhanced);
        double biasSignal = currentClean ? 0.0 : clipped;
        if (voicingFade_ >= 1.0f) {
          clipSlots_[1].valid = false;
        } else {
          const bool targetClean = targetVoicing_ == static_cast<int>(Voicing::Clean);
          const double c1 = shape(targetClean ? g * bandPassed : u, targetVoicing_, 1, antialias, enhanced);
          clipped = (1.0 - voicingFade_) * clipped + voicingFade_ * c1;
          biasSignal = (1.0 - voicingFade_) * biasSignal + voicingFade_ * (targetClean ? 0.0 : c1);
          voicingFade_ += fadeStep;
          if (voicingFade_ >= 1.0f) {
            voicingFade_ = 1.0f;
            currentVoicing_ = targetVoicing_;
          }
        }
        // Leak integrator models dynamic self-biasing charge (tau = 25 ms, 15% coupling factor)
        bias_ += biasK * (0.15 * biasSignal - bias_);
        if (currentClean && voicingFade_ >= 1.0f) {
          odDcIn_ = odDcOut_ = 0.0;
        } else {
          // Output coupling cap blocks asymmetric diode DC before Amp NAM.
          const double dcRemoved = clipped - odDcIn_ + odDcR * odDcOut_;
          odDcIn_ = clipped;
          odDcOut_ = dcRemoved;
          clipped = dcRemoved;
        }
        // Keep the Tight HPF mid-focus contour active even at Drive 0% (distortionless)
        // while smoothly blending in diode saturation as Drive rises.
        const double clipMix = std::sqrt(static_cast<double>(smoothDrive_));
        const double cleanMid = 1.35 * bandPassed;
        const double dryWeight = 0.55 + 0.45 * clipMix;
        const double pedal = dryWeight * x + (1.0 - clipMix) * cleanMid + clipMix * clipped;
        double toneOut = 0.0;
        if (enhanced) {
          const double vTone = (pedal - tone_) * toneK;
          toneOut = vTone + tone_;
          tone_ = toneOut + vTone;
        } else {
          tone_ += toneK * (pedal - tone_);
          toneOut = tone_;
        }
        s[i] = static_cast<float>(x + on * (toneOut * level - x));
      }
    }
    if (onTarget == 0.0f && smoothOn_ < 1.0e-4f) reset();
  }

  // Pre-clip high-pass filter response (dB) for the variable tight/cut control.
  static double preClipHighPassResponseDb(
      double hz, double rate, float tightHz,
      bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeAnalogStages)) noexcept {
    const float tight = std::isfinite(tightHz)
        ? std::clamp(tightHz, kTightMinHz, kTightMaxHz) : kTightDefault;
    const double safeRate = std::max(1.0, rate);
    if (enhanced) {
      if (hz <= 0.0) return -120.0;
      if (hz >= 0.5 * safeRate) return 0.0;
      const double g = std::tan(kPi * std::min(static_cast<double>(tight), 0.45 * safeRate) / safeRate);
      const double t = std::tan(kPi * hz / safeRate);
      if (t <= 1.0e-12) return -120.0;
      const double ratio = g / t;
      return -10.0 * std::log10(1.0 + ratio * ratio);
    }
    const double k = onePole(tight, rate);
    const double w = 2.0 * kPi * hz / rate;
    const double re = 1.0 - (1.0 - k) * std::cos(w);
    const double im = (1.0 - k) * std::sin(w);
    const double numRe = (1.0 - k) * (1.0 - std::cos(w));
    const double numIm = (1.0 - k) * std::sin(w);
    const double denMagSq = re * re + im * im;
    const double numMagSq = numRe * numRe + numIm * numIm;
    if (denMagSq <= 0.0 || numMagSq <= 0.0) return -60.0;
    return 10.0 * std::log10(numMagSq / denMagSq);
  }

  // Linear part after the clipper (Tone + Level), as drawn on the Sculpt graph.
  static double postClipResponseDb(
      double hz, double rate, float toneAmount, float levelDb,
      bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeAnalogStages)) noexcept {
    const float tone = std::isfinite(toneAmount)
        ? std::clamp(toneAmount * 0.01f, 0.0f, 1.0f) : kToneDefault * 0.01f;
    const float level = std::isfinite(levelDb)
        ? std::clamp(levelDb, kLevelMinDb, kLevelMaxDb) : 0.0f;
    const double safeRate = std::max(1.0, rate);
    if (enhanced) {
      if (hz <= 0.0) return level;
      if (hz >= 0.5 * safeRate) return -120.0 + level;
      const double g = std::tan(kPi * std::min(toneHz(tone), 0.45 * safeRate) / safeRate);
      const double t = std::tan(kPi * hz / safeRate);
      const double ratio = t / std::max(1.0e-12, g);
      return -10.0 * std::log10(1.0 + ratio * ratio) + level;
    }
    // |H| of y += k (x - y): k / |1 - (1 - k) e^-jw|.
    const double k = onePole(std::min(toneHz(tone), 0.45 * rate), rate);
    const double w = 2.0 * kPi * hz / rate;
    const double re = 1.0 - (1.0 - k) * std::cos(w);
    const double im = (1.0 - k) * std::sin(w);
    return 20.0 * std::log10(k / std::sqrt(re * re + im * im)) + level;
  }

  static double toneHz(float tone01) noexcept {
    return 700.0 * std::pow(12.0, static_cast<double>(tone01));
  }
  // Audio-taper 500k Drive pot.
  static double driveOhms(float drive01) noexcept {
    return 500.0e3 * (std::pow(100.0, static_cast<double>(drive01)) - 1.0) / 99.0;
  }
  static double branchGain(float drive01) noexcept {
    return (51.0e3 + driveOhms(drive01)) / 4.7e3;
  }
  static double feedbackLowPassHz(float drive01) noexcept {
    return 1.0 / (2.0 * kPi * (51.0e3 + driveOhms(drive01)) * 51.0e-12);
  }
  // Four diode curves plus a linear, diode-free feedback branch:
  // 0: Classic TS (symmetric silicon, Vth = 0.25V, conduction knee p = 2)
  // 1: Asymmetric SD-1 (silicon diode array: 2 pos 0.50V, 1 neg 0.25V, p = 2)
  // 2: LED Turbo (red LEDs, Vth = 0.60V, sharp forward conduction knee p = 4)
  // 3: Germanium (vintage Ge diodes, Vth = 0.15V, soft warm compression knee p = 4/3)
  // 4: Clean / No Diodes (linear boost; Drive, Tight, Tone and Level still apply)
  static double clip(double u, int voicing = 0) noexcept {
    switch (voicing) {
      case static_cast<int>(Voicing::Clean):
        return u;
      case 1: { // Asymmetric SD-1 (silicon array, p = 2)
        if (u >= 0.0) {
          const double v = u / 0.50;
          return 0.50 * v / std::sqrt(1.0 + v * v);
        } else {
          const double v = u / 0.25;
          return 0.25 * v / std::sqrt(1.0 + v * v);
        }
      }
      case 2: { // LED Turbo (High headroom red LEDs with sharp knee p = 4)
        const double v = u / 0.60;
        const double v2 = v * v;
        return 0.60 * v / std::sqrt(std::sqrt(1.0 + v2 * v2));
      }
      case 3: { // Germanium (Warm, early compression with soft vintage knee p = 4/3)
        const double v = u / 0.15;
        const double absV = std::fabs(v);
        const double z = 1.0 + absV * std::cbrt(absV);
        return 0.15 * v / std::sqrt(z * std::sqrt(z));
      }
      case 0:   // Classic TS (Symmetric silicon, p = 2)
      default: {
        const double v = u / kDiodeLevel;
        return kDiodeLevel * v / std::sqrt(1.0 + v * v);
      }
    }
  }

  // Antiderivative of clip() in u, for antiderivative antialiasing.
  static double clipIntegral(double u, int voicing) noexcept {
    switch (voicing) {
      case static_cast<int>(Voicing::Clean):
        return 0.5 * u * u;
      case 1: {
        const double a = u >= 0.0 ? 0.50 : 0.25;
        const double v = u / a;
        return a * a * (std::sqrt(1.0 + v * v) - 1.0);
      }
      case 2:
        return 0.60 * 0.60 * ledIntegral().value(std::fabs(u) / 0.60);
      case 3:
        return 0.15 * 0.15 * germaniumIntegral().value(std::fabs(u) / 0.15);
      case 0:
      default: {
        const double v = u / kDiodeLevel;
        return kDiodeLevel * kDiodeLevel * std::sqrt(1.0 + v * v);
      }
    }
  }

  // Below this rate the two-sample average of the antialiased clipper is an
  // audible treble loss, so the clipper stays instantaneous.
  static constexpr double kAntialiasMinRate = 352000.0;
  static constexpr double kHighPassHz = 720.0;
  static constexpr double kDiodeLevel = 0.25;

 private:
  static constexpr size_t kChunk = 32;
  static constexpr double kPi = 3.14159265358979323846;

  // Integral from 0 to v of v / (1 + v^p)^(1/p), the normalized diode curve
  // of the LED (p = 4) and Germanium (p = 4/3) voicings. These have no closed
  // form: a Hermite table covers v < kMax and a series covers the rest.
  struct PNormIntegral {
    static constexpr int kCells = 2048;
    static constexpr double kMax = 32.0;
    static constexpr double kStep = kMax / kCells;

    explicit PNormIntegral(bool cubeRootKnee) : cubeRoot_(cubeRootKnee) {
      static constexpr double nodes[5] = {-0.9061798459386640, -0.5384693101056831, 0.0,
                                          0.5384693101056831, 0.9061798459386640};
      static constexpr double weights[5] = {0.2369268850561891, 0.4786286704993665,
                                            0.5688888888888889, 0.4786286704993665,
                                            0.2369268850561891};
      integral_[0] = 0.0;
      slope_[0] = 0.0;
      for (int c = 0; c < kCells; ++c) {
        const double mid = (c + 0.5) * kStep;
        double sum = 0.0;
        for (int k = 0; k < 5; ++k) sum += weights[k] * curve(mid + 0.5 * kStep * nodes[k]);
        integral_[static_cast<size_t>(c + 1)] = integral_[static_cast<size_t>(c)] + 0.5 * kStep * sum;
        slope_[static_cast<size_t>(c + 1)] = curve((c + 1) * kStep);
      }
      tailOffset_ = integral_[kCells] - tail(kMax);
    }

    double value(double v) const noexcept {
      if (v >= kMax) return tailOffset_ + tail(v);
      const double position = v / kStep;
      const int cell = std::min(kCells - 1, static_cast<int>(position));
      const double t = position - cell;
      const double t2 = t * t, t3 = t2 * t;
      const size_t i = static_cast<size_t>(cell);
      return (2.0 * t3 - 3.0 * t2 + 1.0) * integral_[i] + (t3 - 2.0 * t2 + t) * kStep * slope_[i] +
             (3.0 * t2 - 2.0 * t3) * integral_[i + 1] + (t3 - t2) * kStep * slope_[i + 1];
    }

   private:
    double curve(double v) const noexcept {
      if (cubeRoot_) {
        const double z = 1.0 + v * std::cbrt(v);
        return v / std::sqrt(z * std::sqrt(z));
      }
      const double v2 = v * v;
      return v / std::sqrt(std::sqrt(1.0 + v2 * v2));
    }
    // Termwise integral of the large-v series of the curve.
    double tail(double v) const noexcept {
      if (cubeRoot_) {
        const double x = 1.0 / std::cbrt(v);
        const double x2 = x * x, x4 = x2 * x2;
        return v + x * (9.0 / 4.0 - (63.0 / 160.0) * x4 + (77.0 / 384.0) * x4 * x4);
      }
      const double x = 1.0 / v;
      const double x3 = x * x * x;
      return v + x3 * (1.0 / 12.0 - (5.0 / 224.0) * x3 * x);
    }

    bool cubeRoot_;
    double tailOffset_ = 0.0;
    std::array<double, kCells + 1> integral_{};
    std::array<double, kCells + 1> slope_{};
  };

  static const PNormIntegral& ledIntegral() noexcept {
    static const PNormIntegral table(false);
    return table;
  }
  static const PNormIntegral& germaniumIntegral() noexcept {
    static const PNormIntegral table(true);
    return table;
  }

  struct ClipSlot {
    double x = 0.0;
    double integral = 0.0;
    double prevSeg = 0.0;
    int voicing = 0;
    bool valid = false;
  };

  // The diode curve of one voicing. In enhanced mode, 2x midpoint-oversampled
  // ADAA1 ([0.25, 0.5, 0.25] weighting over [xPrev, xMid, x]) removes diode
  // harmonic foldback down to 44.1 kHz without single-step boxcar HF droop.
  double shape(double x, int voicing, int slotIndex, bool antialias,
               bool midpointAdaa = true) noexcept {
    ClipSlot& slot = clipSlots_[static_cast<size_t>(slotIndex)];
    if (!antialias || voicing == static_cast<int>(Voicing::Clean)) {
      slot.valid = false;
      return clip(x, voicing);
    }
    const double integral = clipIntegral(x, voicing);
    if (!midpointAdaa) {
      double y;
      if (!slot.valid || slot.voicing != voicing) {
        y = clip(x, voicing);
      } else {
        const double dx = x - slot.x;
        y = std::fabs(dx) > 1.0e-5 ? (integral - slot.integral) / dx
                                   : clip(0.5 * (slot.x + x), voicing);
      }
      slot.x = x;
      slot.integral = integral;
      slot.prevSeg = y;
      slot.voicing = voicing;
      slot.valid = true;
      return y;
    }

    if (!slot.valid || slot.voicing != voicing) {
      const double y0 = clip(x, voicing);
      slot.x = x;
      slot.integral = integral;
      slot.prevSeg = y0;
      slot.voicing = voicing;
      slot.valid = true;
      return y0;
    }
    const double xMid = 0.5 * (slot.x + x);
    const double halfDx = xMid - slot.x;
    double sMid = 0.0, sCur = 0.0;
    if (std::fabs(halfDx) > 1.0e-6) {
      const double iMid = clipIntegral(xMid, voicing);
      sMid = (iMid - slot.integral) / halfDx;
      sCur = (integral - iMid) / (x - xMid);
    } else {
      sMid = clip(0.5 * (slot.x + xMid), voicing);
      sCur = clip(0.5 * (xMid + x), voicing);
    }
    const double y = 0.25 * slot.prevSeg + 0.5 * sMid + 0.25 * sCur;
    slot.x = x;
    slot.integral = integral;
    slot.prevSeg = sCur;
    slot.voicing = voicing;
    slot.valid = true;
    return y;
  }

  std::array<ClipSlot, 2> clipSlots_{};

  static double onePole(double hz, double rate) noexcept {
    return 1.0 - std::exp(-2.0 * kPi * hz / std::max(1.0, rate));
  }
  static double tptOnePole(double hz, double rate) noexcept {
    const double safeRate = std::max(1.0, rate);
    const double g = std::tan(kPi * std::min(hz, 0.45 * safeRate) / safeRate);
    return g / (1.0 + g);
  }
  static void glide(float& value, float target, float coeff) noexcept {
    value += (target - value) * coeff;
    if (std::fabs(target - value) < 1.0e-5f) value = target;
  }

  double bass_ = 0.0, lp_ = 0.0, tone_ = 0.0, bias_ = 0.0;
  double odDcIn_ = 0.0, odDcOut_ = 0.0;
  float smoothOn_ = 0.0f, smoothDrive_ = 0.0f, smoothTight_ = kTightDefault, smoothTone_ = 0.0f, smoothLevel_ = 0.0f;
  int currentVoicing_ = 0, targetVoicing_ = 0;
  float voicingFade_ = 1.0f;
  bool primed_ = false;
};

}  // namespace NAMRig
