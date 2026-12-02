// Verifies the post-cabinet space effects in src/space_fx.h:
//   AlignDelay  - nonnegative A/B delays implementing signed cabinet alignment
//   StereoDelay - damped, soft-limited feedback delay
//   PlateReverb - Dattorro tank plus a diffused early-reflection cluster
//
// Replaces the old verify_stereo_space.cpp: Width is no longer a Haas delay
// (it moved into the cabinet mixer in nam_rig_plugin.cpp, guarded by
// tests/test_stereo_output_contract.py), and Room is now this reverb's early
// reflections rather than four fixed taps.
//
// Build: clang++ -O2 -std=c++17 -Isrc tests/verify_space_fx.cpp
#include "space_fx.h"
#include "headphone_monitor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

namespace {
constexpr double kPi = 3.14159265358979323846;

int failures = 0;
void check(bool ok, const char* label) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", label);
  if (!ok) ++failures;
}

bool allFinite(const std::vector<float>& x) {
  for (float v : x) if (!std::isfinite(v)) return false;
  return true;
}

double energy(const std::vector<float>& x, size_t begin, size_t end) {
  double sum = 0.0;
  for (size_t i = begin; i < std::min(end, x.size()); ++i)
    sum += static_cast<double>(x[i]) * x[i];
  return sum;
}

// Energy above roughly 4 kHz, via a crude one-pole complement. Enough to
// prove a damping control is doing something in the right direction.
double highEnergy(const std::vector<float>& x, double rate) {
  const double coeff = 1.0 - std::exp(-2.0 * kPi * 4000.0 / rate);
  double low = 0.0, sum = 0.0;
  for (float v : x) {
    low += (v - low) * coeff;
    const double high = v - low;
    sum += high * high;
  }
  return sum;
}

// Mean energy in each window of a band-pass filtered signal (two passes of
// an RBJ band-pass, Q 1.4).
std::vector<double> bandEnergy(const std::vector<float>& x, double hz, double rate, size_t window) {
  const double w0 = 2.0 * kPi * hz / rate, alpha = std::sin(w0) / 2.8, a0 = 1.0 + alpha;
  const double b0 = alpha / a0, b2 = -alpha / a0, a1 = -2.0 * std::cos(w0) / a0, a2 = (1.0 - alpha) / a0;
  std::vector<double> y(x.begin(), x.end());
  for (int pass = 0; pass < 2; ++pass) {
    double z1 = 0.0, z2 = 0.0;
    for (double& v : y) {
      const double out = b0 * v + z1;
      z1 = -a1 * out + z2;
      z2 = b2 * v - a2 * out;
      v = out;
    }
  }
  std::vector<double> result;
  for (size_t start = 0; start + window <= y.size(); start += window) {
    double sum = 0.0;
    for (size_t i = 0; i < window; ++i) sum += y[start + i] * y[start + i];
    result.push_back(sum / static_cast<double>(window));
  }
  return result;
}

std::vector<float> impulse(size_t count) {
  std::vector<float> x(count, 0.0f);
  x[0] = 1.0f;
  return x;
}

std::vector<float> tone(size_t count, double rate, double frequency) {
  std::vector<float> x(count);
  for (size_t i = 0; i < count; ++i)
    x[i] = 0.25f * std::sin(2.0 * kPi * frequency * i / rate);
  return x;
}
} // namespace

int main() {
  constexpr double rate = 96000.0;

  // ---- DelayLine bounds safety -------------------------------------------
  {
    NAMRig::DelayLine line;
    line.allocate(64);
    for (int i = 0; i < 200; ++i) line.write(static_cast<float>(i));
    // A stale or non-finite control value must clamp cleanly without UB.
    const float far = line.read(1'000'000);
    const float farFrac = line.readFrac(1.0e9);
    const float zero = line.readFrac(0.0);
    const float farSinc = line.readSinc8(1.0e9);
    const float zeroSinc = line.readSinc8(0.0);
    const float farAlign = line.readAlign(1.0e9);
    const float negAlign = line.readAlign(-5.0);
    const float zeroAlign = line.readAlign(0.0);
    const double nanVal = std::numeric_limits<double>::quiet_NaN();
    const float nanFrac = line.readFrac(nanVal);
    const float nanSinc = line.readSinc8(nanVal);
    const float nanAlign = line.readAlign(nanVal);
    check(std::isfinite(far) && std::isfinite(farFrac) && std::isfinite(zero) &&
              std::isfinite(farSinc) && std::isfinite(zeroSinc) &&
              std::isfinite(farAlign) && std::isfinite(negAlign) && std::isfinite(zeroAlign) &&
              nanFrac == line.read(0) && nanSinc == line.read(0) && nanAlign == line.read(0),
          "DelayLine clamps out-of-range and NaN reads instead of reading past the end or triggering UB");
    check(zeroAlign == line.read(0) &&
              line.readAlign(3.0) == line.read(3) &&
              line.readAlign(15.0) == line.read(15) &&
              line.readAlign(20.0) == line.read(20),
          "DelayLine::readAlign is exact at zero and integer delays");
    check(line.capacity() == 64,
          "DelayLine reports the usable capacity it was allocated for");
  }
  {
    // A small DelayLine (< 31 samples) must fall back cleanly instead of
    // smearing trailing 32-tap causal FIR weights onto read(capacity()).
    NAMRig::DelayLine tiny;
    tiny.allocate(16);
    tiny.write(1.0f);
    for (int i = 0; i < 16; ++i) tiny.write(0.0f);
    check(tiny.capacity() == 16 &&
              std::fabs(tiny.readSinc8(1.5)) < 1.0e-6f &&
              std::fabs(tiny.readAlign(1.5)) < 1.0e-6f,
          "DelayLine sub-31 capacity reads do not clamp trailing FIR taps onto an impulse at capacity");
  }

  // ---- AlignDelay --------------------------------------------------------
  {
    NAMRig::AlignDelay invalidInit;
    invalidInit.initialize(std::numeric_limits<double>::quiet_NaN(), -5.0);
    auto probeL = impulse(128), probeR = impulse(128);
    invalidInit.process(probeL.data(), probeR.data(), probeL.size(), 1.0f);
    check(allFinite(probeL) && allFinite(probeR),
          "AlignDelay::initialize sanitizes non-finite rate and negative maxMs");
  }
  {
    NAMRig::AlignDelay align;
    align.initialize(rate, 10.0);
    auto left = impulse(4096), right = impulse(4096);
    const auto reference = left;
    align.process(left.data(), right.data(), left.size(), 0.0f);
    check(std::memcmp(left.data(), reference.data(),
                      left.size() * sizeof(float)) == 0,
          "AlignDelay at 0 ms is bit-transparent");
  }
  {
    NAMRig::AlignDelay align;
    align.initialize(rate, 10.0);
    auto left = impulse(4096), right = impulse(4096);
    align.process(left.data(), right.data(), left.size(), 5.0f);
    size_t peak = 0;
    for (size_t i = 0; i < left.size(); ++i)
      if (std::fabs(left[i]) > std::fabs(left[peak])) peak = i;
    const size_t expected = static_cast<size_t>(rate * 0.005);
    // The control glides, so the first block lands on the target only because
    // the line primes itself on its first call.
    check(peak == expected,
          "AlignDelay places the impulse at exactly the requested 5 ms");
    check(std::fabs(left[peak] - 1.0f) < 1.0e-5f,
          "AlignDelay preserves the impulse amplitude");
  }
  {
    // AlignDelay causal FIR interpolation must preserve high-frequency energy.
    // At 96 kHz, a 20 kHz tone delayed by 5.5 samples (fractional f=0.5) must
    // not suffer the ~2 dB treble roll-off of linear interpolation.
    NAMRig::AlignDelay align;
    align.initialize(rate, 10.0);
    const float delayMs = static_cast<float>(5.5 / rate * 1000.0);
    auto left = tone(8192, rate, 20000.0);
    auto right = left;
    const double inEnergy = energy(left, 512, 8192);
    align.process(left.data(), right.data(), left.size(), delayMs);
    const double outEnergy = energy(left, 512, 8192);
    const double ratioDb = 10.0 * std::log10(outEnergy / inEnergy);
    char label[128];
    std::snprintf(label, sizeof(label),
                  "AlignDelay causal FIR preserves 20 kHz energy at 5.5 smp (ratio: %+.3f dB)",
                  ratioDb);
    check(std::fabs(ratioDb) < 0.15, label);
  }
  {
    // AlignDelay at 0 ms must remain strictly zero-latency bit-transparent,
    // and non-finite delay requests must remain safe and finite.
    NAMRig::AlignDelay align;
    align.initialize(48000.0, 20.0);
    auto origL = tone(512, 48000.0, 1234.0);
    auto origR = tone(512, 48000.0, 2345.0);
    auto left = origL;
    auto right = origR;
    align.process(left.data(), right.data(), left.size(), 0.0f);
    bool bitExactZero = true;
    for (size_t i = 0; i < left.size(); ++i) {
      if (left[i] != origL[i] || right[i] != origR[i]) {
        bitExactZero = false;
        break;
      }
    }
    check(bitExactZero, "AlignDelay at 0 ms is bit-transparent (zero latency)");

    align.process(left.data(), right.data(), left.size(),
                  std::numeric_limits<float>::quiet_NaN());
    check(allFinite(left) && allFinite(right),
          "AlignDelay guards non-finite delayMs safely");
  }
  {
    // Unified 32-tap causal LS-FIR (< 15 samples) + Kaiser-32 (>= 15 samples)
    // eliminates the severe sub-3-sample treble roll-off of linear / Catmull-Rom
    // interpolation at both 48 kHz and 96 kHz.
    for (double sessionRate : {48000.0, 96000.0}) {
      for (double samples : {0.5, 1.5, 2.5, 15.5}) {
        NAMRig::AlignDelay align;
        align.initialize(sessionRate, 10.0);
        const float delayMs = static_cast<float>(samples / sessionRate * 1000.0);
        const double testHz = (sessionRate <= 48000.0) ? 12000.0 : 20000.0;
        auto left = tone(8192, sessionRate, testHz);
        auto right = left;
        const double inEnergy = energy(left, 2048, 8192);
        align.process(left.data(), right.data(), left.size(), delayMs);
        const double outEnergy = energy(left, 2048, 8192);
        const double ratioDb = 10.0 * std::log10(outEnergy / inEnergy);
        const double limitDb = (sessionRate <= 48000.0) ? 0.65 : 0.45;
        char label[160];
        std::snprintf(label, sizeof(label),
                      "AlignDelay preserves %.0f Hz at %.0f Hz/%.1f smp (ratio: %+.3f dB)",
                      testHz, sessionRate, samples, ratioDb);
        check(allFinite(left) && std::fabs(ratioDb) < limitDb, label);
      }
    }
  }
  {
    // Full-spectrum peak gain cap (<= +0.25 dB up to Nyquist), passband complex
    // accuracy (u <= 0.45), and low-frequency phase delay positivity/accuracy
    // across critical sub-sample, mid, and causal->sinc handoff delays.
    double maxGainDb = -200.0;
    double worstPbErrDb = -200.0;
    double worst80HzDelayErr = 0.0;
    double worst1kHzDelayErr = 0.0;
    for (double d : {0.125, 0.25, 0.5, 0.609375, 0.68, 0.75, 1.5, 2.5, 5.5, 14.5, 14.99, 15.5}) {
      NAMRig::DelayLine cosLine, sinLine;
      cosLine.allocate(64);
      sinLine.allocate(64);
      for (int bin = 1; bin <= 256; ++bin) {
        const double w = kPi * static_cast<double>(bin) / 256.0;
        cosLine.clear();
        sinLine.clear();
        for (int n = 0; n < 64; ++n) {
          cosLine.write(static_cast<float>(std::cos(w * n)));
          sinLine.write(static_cast<float>(std::sin(w * n)));
        }
        const double outRe = cosLine.readAlign(d);
        const double outIm = sinLine.readAlign(d);
        // Normalize out phase by e^{j * w * 63} to obtain H(e^{jw}, d).
        const double refRe = std::cos(w * 63.0);
        const double refIm = std::sin(w * 63.0);
        const double hRe = outRe * refRe + outIm * refIm;
        const double hIm = outIm * refRe - outRe * refIm;
        const double magDb = 20.0 * std::log10(std::max(1.0e-12, std::hypot(hRe, hIm)));
        maxGainDb = std::max(maxGainDb, magDb);
        if (bin <= 115) { // u <= 0.449
          const double dRe = std::cos(w * d);
          const double dIm = -std::sin(w * d);
          const double errDb = 20.0 * std::log10(std::max(1.0e-12, std::hypot(hRe - dRe, hIm - dIm)));
          worstPbErrDb = std::max(worstPbErrDb, errDb);
        }
      }

      const auto measurePhaseDelay = [&](double hz) {
        const double w = 2.0 * kPi * hz / 48000.0;
        cosLine.clear();
        sinLine.clear();
        for (int n = 0; n < 64; ++n) {
          cosLine.write(static_cast<float>(std::cos(w * n)));
          sinLine.write(static_cast<float>(std::sin(w * n)));
        }
        const double outRe = cosLine.readAlign(d);
        const double outIm = sinLine.readAlign(d);
        const double refRe = std::cos(w * 63.0);
        const double refIm = std::sin(w * 63.0);
        const double hRe = outRe * refRe + outIm * refIm;
        const double hIm = outIm * refRe - outRe * refIm;
        const double phase = std::atan2(hIm, hRe); // expected ~ -w * d
        return -phase / w;
      };
      const double pd80 = measurePhaseDelay(80.0);
      const double pd1k = measurePhaseDelay(1000.0);
      worst80HzDelayErr = std::max(worst80HzDelayErr, std::fabs(pd80 - d));
      worst1kHzDelayErr = std::max(worst1kHzDelayErr, std::fabs(pd1k - d));
    }
    char specLabel[200];
    std::snprintf(specLabel, sizeof(specLabel),
                  "DelayLine::readAlign obeys peak cap and passband/low-freq delay accuracy "
                  "(maxGain: %+.3f dB, pb45: %.1f dB, err80Hz: %.4f smp, err1kHz: %.4f smp)",
                  maxGainDb, worstPbErrDb, worst80HzDelayErr, worst1kHzDelayErr);
    check(maxGainDb < 0.25 && worstPbErrDb < -23.0 &&
              worst80HzDelayErr < 0.03 && worst1kHzDelayErr < 0.15,
          specLabel);
  }
  {
    // Dual-cab comb-filtering accuracy at 48 kHz: summing a direct signal with an
    // AlignDelay-shifted copy must match ideal fractional delay comb response and
    // produce deep destructive cancellation at half-period frequencies.
    constexpr double kRate48 = 48000.0;
    for (double samples : {0.5, 1.5, 2.5, 15.5}) {
      NAMRig::AlignDelay align;
      align.initialize(kRate48, 10.0);
      const float delayMs = static_cast<float>(samples / kRate48 * 1000.0);

      // True unweighted transfer error across guitar & cab upper band (1, 4, 8 kHz)
      double maxCombErrDb = -200.0;
      for (double hz : {1000.0, 4000.0, 8000.0}) {
        align.reset();
        auto direct = tone(8192, kRate48, hz);
        auto delayed = direct;
        auto scratch = direct;
        align.process(delayed.data(), scratch.data(), delayed.size(), delayMs);
        double errE = 0.0, refE = 0.0;
        const double w = 2.0 * kPi * hz / kRate48;
        for (size_t i = 2048; i < 8192; ++i) {
          const double idealDelayed = 0.25 * std::sin(w * (static_cast<double>(i) - samples));
          const double idealComb = 0.5 * (static_cast<double>(direct[i]) + idealDelayed);
          const double actualComb = 0.5 * (static_cast<double>(direct[i]) + delayed[i]);
          const double diff = actualComb - idealComb;
          errE += diff * diff;
          // 0.5 * tone has amplitude 0.125, matching the 0.5 factor inside actualComb - idealComb.
          refE += 0.125 * 0.125 * 0.5;
        }
        const double errDb = 10.0 * std::log10(std::max(errE, 1e-18) / refE);
        if (errDb > maxCombErrDb) maxCombErrDb = errDb;
      }
      char combLabel[160];
      std::snprintf(combLabel, sizeof(combLabel),
                    "AlignDelay dual-cab comb matches ideal across 1-8 kHz @ %.1f smp (worst err: %.1f dB)",
                    samples, maxCombErrDb);
      check(maxCombErrDb < -24.0, combLabel);

      // Destructive cancellation notch when samples >= 1.5 (notch within passband)
      if (samples >= 1.5) {
        align.reset();
        const double notchHz = kRate48 / (2.0 * samples);
        auto direct = tone(8192, kRate48, notchHz);
        auto delayed = direct;
        auto scratch = direct;
        align.process(delayed.data(), scratch.data(), delayed.size(), delayMs);
        double directE = 0.0, sumE = 0.0;
        for (size_t i = 2048; i < 8192; ++i) {
          const double s = 0.5 * (static_cast<double>(direct[i]) + delayed[i]);
          directE += static_cast<double>(direct[i]) * direct[i];
          sumE += s * s;
        }
        const double notchDb = 10.0 * std::log10(std::max(sumE, 1e-18) / directE);
        char notchLabel[160];
        std::snprintf(notchLabel, sizeof(notchLabel),
                      "AlignDelay comb notch @ %.1f smp (%.0f Hz) attenuates deeply (%.1f dB)",
                      samples, notchHz, notchDb);
        check(notchDb < -24.0, notchLabel);
      }
    }
  }
  {
    // DelayLine::readAlign quadrature sweeps from [0.0 -> 3.5] and [14.5 -> 15.5]
    // at both 1 kHz and 4 kHz must glide smoothly with bounded phase-rate slew.
    constexpr double kRate48 = 48000.0;
    constexpr double kStepD = 0.002;
    auto measureMaxSlewRatio = [&](double hz, double startD, int steps) {
      const double w = 2.0 * kPi * hz / kRate48;
      NAMRig::DelayLine cosLine, sinLine;
      cosLine.allocate(128);
      sinLine.allocate(128);
      for (int i = 0; i < 200; ++i) {
        cosLine.write(static_cast<float>(std::cos(w * i)));
        sinLine.write(static_cast<float>(std::sin(w * i)));
      }
      double maxDelta = 0.0;
      double prevRe = cosLine.readAlign(startD);
      double prevIm = sinLine.readAlign(startD);
      for (int s = 1; s <= steps; ++s) {
        const double d = startD + kStepD * s;
        const double curRe = cosLine.readAlign(d);
        const double curIm = sinLine.readAlign(d);
        maxDelta = std::max(maxDelta, std::hypot(curRe - prevRe, curIm - prevIm));
        prevRe = curRe;
        prevIm = curIm;
      }
      return maxDelta / (w * kStepD);
    };
    const double slewLow1k = measureMaxSlewRatio(1000.0, 0.0, 1750);
    const double slewLow4k = measureMaxSlewRatio(4000.0, 0.0, 1750);
    const double slewHandoff1k = measureMaxSlewRatio(1000.0, 14.5, 500);
    const double slewHandoff4k = measureMaxSlewRatio(4000.0, 14.5, 500);
    char sweepLabel[200];
    std::snprintf(sweepLabel, sizeof(sweepLabel),
                  "DelayLine::readAlign sweeps smoothly without integer/handoff spikes "
                  "(slew ratio 1k: %.2fx/%.2fx, 4k: %.2fx/%.2fx)",
                  slewLow1k, slewHandoff1k, slewLow4k, slewHandoff4k);
    check(slewLow1k < 1.6 && slewLow4k < 1.6 &&
              slewHandoff1k < 1.2 && slewHandoff4k < 1.2,
          sweepLabel);
  }
  {
    // A request beyond the allocation must clamp to the maximum, not wrap.
    NAMRig::AlignDelay align;
    align.initialize(rate, 10.0);
    auto left = impulse(8192), right = impulse(8192);
    align.process(left.data(), right.data(), left.size(), 1000.0f);
    size_t peak = 0;
    for (size_t i = 0; i < left.size(); ++i)
      if (std::fabs(left[i]) > std::fabs(left[peak])) peak = i;
    check(allFinite(left) && peak <= static_cast<size_t>(rate * 0.010) + 2,
          "AlignDelay clamps an over-range request to its maximum");
  }
  for (double sessionRate : {48000.0, 96000.0}) {
    NAMRig::AlignDelay align;
    align.initialize(sessionRate, 12.0);
    auto dirtyL = tone(2048, sessionRate, 317.0), dirtyR = dirtyL;
    align.process(dirtyL.data(), dirtyR.data(), dirtyL.size(), 8.0f);
    for (bool reinitialize : {false, true}) {
      if (reinitialize) align.initialize(sessionRate == 48000.0 ? 96000.0 : 48000.0, 12.0);
      else align.reset();
      const double currentRate = reinitialize
          ? (sessionRate == 48000.0 ? 96000.0 : 48000.0) : sessionRate;
      auto left = impulse(4096), right = impulse(4096);
      for (float& v : right) v *= -0.5f;
      align.process(left.data(), right.data(), left.size(), 3.0f);
      const size_t expected = static_cast<size_t>(currentRate * 0.003);
      double error = 0.0;
      for (size_t i = 0; i < left.size(); ++i) {
        error += std::fabs(left[i] - (i == expected ? 1.0f : 0.0f));
        error += std::fabs(right[i] - (i == expected ? -0.5f : 0.0f));
      }
      check(error < 1.0e-5, reinitialize
          ? "AlignDelay initialize after priming clears history and primes at the new rate"
          : "AlignDelay reset clears history and primes both channels at the new target");
    }

    for (int compensation : {0, 23, 35, 41}) {
      for (float signedMs : {-10.0f, -3.5f, 0.0f, 3.5f, 10.0f}) {
        NAMRig::AlignDelay a, b;
        a.initialize(sessionRate, 12.0);
        b.initialize(sessionRate, 12.0);
        auto aL = std::vector<float>(4096, 0.0f), aR = aL;
        auto bL = impulse(4096), bR = bL;
        // A's converter has already contributed C samples; B must retain C
        // even when a negative user offset moves only A later.
        aL[compensation] = 1.0f;
        aR[compensation] = -0.5f;
        bR[0] = -0.5f;
        a.process(aL.data(), aR.data(), aL.size(), std::max(-signedMs, 0.0f));
        b.process(bL.data(), bR.data(), bL.size(),
                  static_cast<float>(1000.0 * compensation / sessionRate) +
                  std::max(signedMs, 0.0f));
        const size_t expectedA = compensation +
            static_cast<size_t>(std::llround(sessionRate * std::max(-signedMs, 0.0f) * 0.001));
        const size_t expectedB = compensation +
            static_cast<size_t>(std::llround(sessionRate * std::max(signedMs, 0.0f) * 0.001));
        double error = 0.0;
        for (size_t i = 0; i < aL.size(); ++i) {
          error += std::fabs(aL[i] - (i == expectedA ? 1.0f : 0.0f));
          error += std::fabs(aR[i] - (i == expectedA ? -0.5f : 0.0f));
          error += std::fabs(bL[i] - (i == expectedB ? 1.0f : 0.0f));
          error += std::fabs(bR[i] - (i == expectedB ? -0.5f : 0.0f));
        }
        char label[160];
        std::snprintf(label, sizeof(label),
                      "signed alignment %.1f ms at %.0f Hz keeps C=%d: A=%zu, B=%zu samples, both channels",
                      signedMs, sessionRate, compensation, expectedA, expectedB);
        check(allFinite(aL) && allFinite(aR) && allFinite(bL) && allFinite(bR) &&
                  error < 5.0e-4, label);
      }
    }
  }
  {
    NAMRig::AlignDelay wholeA, wholeB, splitA, splitB;
    for (auto* align : {&wholeA, &wholeB, &splitA, &splitB}) align->initialize(rate, 12.0);
    bool identical = true;
    for (float signedMs : {-10.0f, 10.0f, 0.0f, -3.5f}) {
      auto aL = tone(32768, rate, 317.0), aR = tone(32768, rate, 997.0);
      auto bL = aL, bR = aR;
      auto splitAL = aL, splitAR = aR, splitBL = bL, splitBR = bR;
      const float delayA = std::max(-signedMs, 0.0f);
      const float delayB = static_cast<float>(1000.0 * 41 / rate) + std::max(signedMs, 0.0f);
      wholeA.process(aL.data(), aR.data(), aL.size(), delayA);
      wholeB.process(bL.data(), bR.data(), bL.size(), delayB);
      const size_t blocks[] = {1, 17, 64, 127, 128, 256, 513};
      for (size_t offset = 0, block = 0; offset < aL.size(); ++block) {
        const size_t count = std::min(blocks[block % 7], aL.size() - offset);
        splitA.process(splitAL.data() + offset, splitAR.data() + offset, count, delayA);
        splitB.process(splitBL.data() + offset, splitBR.data() + offset, count, delayB);
        offset += count;
      }
      for (auto buffers : {std::pair{&aL, &splitAL}, {&aR, &splitAR},
                           {&bL, &splitBL}, {&bR, &splitBR}})
        identical &= allFinite(*buffers.first) &&
                     std::memcmp(buffers.first->data(), buffers.second->data(), aL.size() * sizeof(float)) == 0;
    }
    check(identical, "both signed alignment lines glide identically across irregular host block boundaries");
  }

  // ---- StereoDelay ------------------------------------------------------
  {
    NAMRig::StereoDelay delay;
    delay.initialize(rate);
    auto left = impulse(96000), right = impulse(96000);
    const auto reference = left;
    delay.process(left.data(), right.data(), left.size(), 400.0f, 50.0f, 40.0f,
                  0.0f);
    check(std::memcmp(left.data(), reference.data(),
                      left.size() * sizeof(float)) == 0,
          "StereoDelay at Mix 0 is bit-transparent");
  }
  {
    NAMRig::StereoDelay delay;
    delay.initialize(rate);
    auto left = impulse(96000), right = impulse(96000);
    delay.process(left.data(), right.data(), left.size(), 100.0f, 50.0f, 40.0f,
                  100.0f);
    const size_t tap = static_cast<size_t>(rate * 0.1);
    const double first = energy(left, tap - 8, tap + 8);
    const double second = energy(left, 2 * tap - 8, 2 * tap + 8);
    const double third = energy(left, 3 * tap - 8, 3 * tap + 8);
    check(allFinite(left) && first > 0.1 && second < first && third < second &&
              third > 0.0,
          "StereoDelay repeats at the requested time and decays");
  }
  {
    // Damping must remove treble from the repeats, not the dry signal.
    NAMRig::StereoDelay bright, dark;
    bright.initialize(rate);
    dark.initialize(rate);
    auto brightL = impulse(48000), brightR = impulse(48000);
    auto darkL = impulse(48000), darkR = impulse(48000);
    bright.process(brightL.data(), brightR.data(), brightL.size(), 50.0f, 70.0f,
                   0.0f, 100.0f);
    dark.process(darkL.data(), darkR.data(), darkL.size(), 50.0f, 70.0f, 100.0f,
                 100.0f);
    const size_t tail = static_cast<size_t>(rate * 0.06);
    std::vector<float> brightTail(brightL.begin() + tail, brightL.end());
    std::vector<float> darkTail(darkL.begin() + tail, darkL.end());
    check(highEnergy(darkTail, rate) < highEnergy(brightTail, rate) * 0.5,
          "StereoDelay damping darkens the repeats");
  }
  {
    // Maximum feedback must be soft-limited, never a runaway.
    NAMRig::StereoDelay delay;
    delay.initialize(rate);
    auto left = tone(static_cast<size_t>(rate * 4.0), rate, 220.0);
    auto right = left;
    delay.process(left.data(), right.data(), left.size(), 60.0f, 100.0f, 30.0f,
                  100.0f);
    float peak = 0.0f;
    for (float v : left) peak = std::max(peak, std::fabs(v));
    check(allFinite(left) && peak < 4.0f,
          "StereoDelay feedback at 100% stays finite and soft-limited");
  }
  {
    NAMRig::StereoDelay whole, split;
    whole.initialize(rate);
    split.initialize(rate);
    auto wholeL = tone(48000, rate, 317.0), wholeR = wholeL;
    auto splitL = wholeL, splitR = wholeL;
    whole.process(wholeL.data(), wholeR.data(), wholeL.size(), 120.0f, 45.0f,
                  35.0f, 60.0f);
    const size_t blocks[] = {1, 17, 64, 511, 128, 3, 997};
    size_t offset = 0, index = 0;
    while (offset < splitL.size()) {
      const size_t n = std::min(blocks[index++ % 7], splitL.size() - offset);
      split.process(splitL.data() + offset, splitR.data() + offset, n, 120.0f,
                    45.0f, 35.0f, 60.0f);
      offset += n;
    }
    float worst = 0.0f;
    for (size_t i = 0; i < wholeL.size(); ++i)
      worst = std::max(worst, std::fabs(wholeL[i] - splitL[i]));
    check(worst < 1.0e-6f,
          "StereoDelay is invariant to host block boundaries");
  }

  // ---- PlateReverb ------------------------------------------------------
  {
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    auto left = impulse(48000), right = impulse(48000);
    const auto reference = left;
    reverb.process(left.data(), right.data(), left.size(), 0.0f, 0.0f, 50.0f,
                   50.0f, 50.0f, 10.0f);
    check(std::memcmp(left.data(), reference.data(),
                      left.size() * sizeof(float)) == 0,
          "PlateReverb at Room 0 / Mix 0 is bit-transparent");
  }
  {
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    auto left = impulse(static_cast<size_t>(rate * 2.0));
    auto right = left;
    reverb.process(left.data(), right.data(), left.size(), 0.0f, 100.0f, 100.0f,
                   100.0f, 0.0f, 0.0f);
    const size_t span = static_cast<size_t>(rate * 0.15);
    const double first = energy(left, span, 2 * span);
    const double middle = energy(left, 6 * span, 7 * span);
    const double last = energy(left, 11 * span, 12 * span);
    check(allFinite(left) && first > middle && middle > last && last > 1.0e-9,
          "PlateReverb tail decays monotonically and stays finite");
    double difference = 0.0;
    for (size_t i = 0; i < left.size(); ++i)
      difference += std::fabs(left[i] - right[i]);
    check(difference > 1.0,
          "PlateReverb output is decorrelated between channels");
  }
  {
    // Room must give early reflections WITHOUT the long tank tail, so it is
    // usable on its own as a tight cabinet room.
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    auto left = impulse(static_cast<size_t>(rate * 1.0));
    auto right = left;
    reverb.process(left.data(), right.data(), left.size(), 100.0f, 0.0f, 100.0f,
                   50.0f, 50.0f, 0.0f);
    const double early = energy(left, 1, static_cast<size_t>(rate * 0.08));
    const double late = energy(left, static_cast<size_t>(rate * 0.4),
                               left.size());
    check(allFinite(left) && early > 1.0e-6 && late < early * 1.0e-3,
          "Room alone gives early reflections with no long tank tail");
  }
  {
    // Decay and size must both extend the tail; damping must darken it.
    const auto tailEnergy = [&](float decay, float size, float damping) {
      NAMRig::PlateReverb reverb;
      reverb.initialize(rate);
      auto left = impulse(static_cast<size_t>(rate * 2.0));
      auto right = left;
      reverb.process(left.data(), right.data(), left.size(), 0.0f, 100.0f,
                     decay, size, damping, 0.0f);
      return energy(left, static_cast<size_t>(rate * 1.0), left.size());
    };
    check(tailEnergy(100.0f, 50.0f, 0.0f) > tailEnergy(0.0f, 50.0f, 0.0f) * 4.0,
          "Reverb Decay lengthens the tail");
    check(tailEnergy(80.0f, 100.0f, 0.0f) > tailEnergy(80.0f, 0.0f, 0.0f),
          "Reverb Size lengthens the tail");

    const auto tailHigh = [&](float damping) {
      NAMRig::PlateReverb reverb;
      reverb.initialize(rate);
      auto left = impulse(static_cast<size_t>(rate * 1.0));
      auto right = left;
      reverb.process(left.data(), right.data(), left.size(), 0.0f, 100.0f,
                     90.0f, 50.0f, damping, 0.0f);
      std::vector<float> tail(left.begin() + static_cast<size_t>(rate * 0.2),
                              left.end());
      return highEnergy(tail, rate);
    };
    check(tailHigh(100.0f) < tailHigh(0.0f) * 0.5,
          "Reverb Damping darkens the tail");
  }
  {
    // Pre-delay must hold the wet signal back so the pick attack stays clear.
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    auto left = impulse(static_cast<size_t>(rate * 0.5));
    auto right = left;
    reverb.process(left.data(), right.data(), left.size(), 100.0f, 100.0f,
                   80.0f, 50.0f, 0.0f, 50.0f);
    const size_t quiet = static_cast<size_t>(rate * 0.04);
    check(energy(left, 1, quiet) < 1.0e-7,
          "Reverb Pre-Delay keeps the first 40 ms after the attack clean");
  }
  {
    NAMRig::PlateReverb whole, split;
    whole.initialize(rate);
    split.initialize(rate);
    auto wholeL = tone(48000, rate, 317.0), wholeR = wholeL;
    auto splitL = wholeL, splitR = wholeL;
    whole.process(wholeL.data(), wholeR.data(), wholeL.size(), 62.0f, 48.0f,
                  55.0f, 40.0f, 35.0f, 12.0f);
    const size_t blocks[] = {1, 17, 64, 511, 128, 3, 997};
    size_t offset = 0, index = 0;
    while (offset < splitL.size()) {
      const size_t n = std::min(blocks[index++ % 7], splitL.size() - offset);
      split.process(splitL.data() + offset, splitR.data() + offset, n, 62.0f,
                    48.0f, 55.0f, 40.0f, 35.0f, 12.0f);
      offset += n;
    }
    float worst = 0.0f;
    for (size_t i = 0; i < wholeL.size(); ++i) {
      worst = std::max(worst, std::fabs(wholeL[i] - splitL[i]));
      worst = std::max(worst, std::fabs(wholeR[i] - splitR[i]));
    }
    check(worst < 1.0e-6f,
          "PlateReverb is invariant to host block boundaries");
  }
  {
    // Re-engaging after a bypass must start from silence, not from a stale
    // tank full of the previous take.
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    auto loudL = tone(48000, rate, 220.0), loudR = loudL;
    reverb.process(loudL.data(), loudR.data(), loudL.size(), 0.0f, 100.0f,
                   100.0f, 50.0f, 0.0f, 0.0f);
    // Mix glides to zero instead of cutting the tail, so the first block at
    // Mix 0 still runs the tank; the next fully-bypassed block clears it.
    std::vector<float> glideL(24000, 0.0f), glideR(24000, 0.0f);
    reverb.process(glideL.data(), glideR.data(), glideL.size(), 0.0f, 0.0f,
                   100.0f, 50.0f, 0.0f, 0.0f);
    std::vector<float> offL(24000, 0.0f), offR(24000, 0.0f);
    reverb.process(offL.data(), offR.data(), offL.size(), 0.0f, 0.0f, 100.0f,
                   50.0f, 0.0f, 0.0f);
    check(energy(offL, 0, offL.size()) == 0.0,
          "PlateReverb stops writing once Mix has glided to zero");
    std::vector<float> backL(24000, 0.0f), backR(24000, 0.0f);
    reverb.process(backL.data(), backR.data(), backL.size(), 0.0f, 100.0f,
                   100.0f, 50.0f, 0.0f, 0.0f);
    check(energy(backL, 0, backL.size()) < 1.0e-12,
          "PlateReverb clears its tank once bypassed, so re-engaging starts silent");
  }

  // ---- Session rates other than 96 kHz ----------------------------------
  for (double sessionRate : {44100.0, 48000.0, 192000.0}) {
    NAMRig::PlateReverb reverb;
    NAMRig::StereoDelay delay;
    NAMRig::AlignDelay align;
    reverb.initialize(sessionRate);
    delay.initialize(sessionRate);
    align.initialize(sessionRate, 10.0);
    auto left = tone(static_cast<size_t>(sessionRate * 0.5), sessionRate, 196.0);
    auto right = left;
    align.process(left.data(), right.data(), left.size(), 3.5f);
    delay.process(left.data(), right.data(), left.size(), 250.0f, 60.0f, 50.0f,
                  70.0f);
    reverb.process(left.data(), right.data(), left.size(), 70.0f, 70.0f, 70.0f,
                   70.0f, 40.0f, 20.0f);
    float peak = 0.0f;
    for (float v : left) peak = std::max(peak, std::fabs(v));
    char label[96];
    std::snprintf(label, sizeof(label),
                  "the full space chain is finite and bounded at %.0f Hz",
                  sessionRate);
    check(allFinite(left) && allFinite(right) && peak < 4.0f, label);
  }

  // A settled feedback path reads whole samples. An interpolated read there
  // loses treble on every repeat, beyond what Damping asks.
  {
    const double rate = 48000.0;
    const size_t count = static_cast<size_t>(rate * 5.0);
    const auto run = [&](double delaySamples) {
      auto left = impulse(count);
      auto right = left;
      NAMRig::StereoDelay delay;
      delay.initialize(rate);
      const float timeMs = static_cast<float>(delaySamples * 1000.0 / rate);
      for (size_t off = 0; off < count; off += 256)
        delay.process(left.data() + off, right.data() + off, std::min<size_t>(256, count - off),
                      timeMs, 85.0f, 0.0f, 100.0f);
      return left;
    };
    const auto whole = run(16002.0);
    const auto fractional = run(16002.4);
    float worst = 0.0f;
    for (size_t i = 0; i < count; ++i) worst = std::max(worst, std::fabs(whole[i] - fractional[i]));
    check(allFinite(fractional) && worst < 1.0e-7f,
          "StereoDelay repeats at a fractional time equal the whole-sample delay: no interpolation loss in the feedback path");
  }
  {
    const double rate = 48000.0;
    const size_t count = static_cast<size_t>(rate * 3.0);
    const size_t window = static_cast<size_t>(rate * 0.1);
    const auto decaySeconds = [&](float sizePercent, double hz) {
      auto left = impulse(count);
      auto right = left;
      NAMRig::PlateReverb reverb;
      reverb.initialize(rate);
      for (size_t off = 0; off < count; off += 256)
        reverb.process(left.data() + off, right.data() + off, std::min<size_t>(256, count - off),
                       0.0f, 100.0f, 85.0f, sizePercent, 0.0f, 10.0f);
      left[0] = 0.0f;
      const auto e = bandEnergy(left, hz, rate, window);
      const double dropDb = 10.0 * std::log10(e[3] / e[23]);
      return 60.0 * 2.0 / std::max(1.0e-6, dropDb);
    };
    const double t12Half = decaySeconds(50.0f, 12000.0), t12Odd = decaySeconds(37.0f, 12000.0);
    const double t8Half = decaySeconds(50.0f, 8000.0);
    char label[200];
    std::snprintf(label, sizeof(label),
                  "PlateReverb keeps its treble with Damping 0: decay %.2f s at 8 kHz, %.2f s and %.2f s at 12 kHz (Size 50, 37)",
                  t8Half, t12Half, t12Odd);
    check(t8Half > 7.0 && t12Half > 5.8 && t12Odd > 5.4, label);
  }
  // A Size change glides without a jump in the tail.
  {
    const double rate = 48000.0;
    const size_t count = static_cast<size_t>(rate * 3.0);
    auto left = tone(count, rate, 440.0);
    auto right = left;
    NAMRig::PlateReverb reverb;
    reverb.initialize(rate);
    float worstStep = 0.0f, previous = 0.0f;
    for (size_t off = 0; off < count; off += 64) {
      const size_t n = std::min<size_t>(64, count - off);
      const float size = off < count / 3 ? 20.0f : 90.0f;
      std::vector<float> dry(left.begin() + static_cast<long>(off), left.begin() + static_cast<long>(off + n));
      reverb.process(left.data() + off, right.data() + off, n, 0.0f, 100.0f, 70.0f, size, 30.0f, 10.0f);
      for (size_t i = 0; i < n; ++i) {
        const float wet = left[off + i] - dry[i];
        if (off + i > static_cast<size_t>(rate * 0.5))
          worstStep = std::max(worstStep, std::fabs(wet - previous));
        previous = wet;
      }
    }
    check(allFinite(left) && worstStep < 0.12f,
          "PlateReverb Size glide, and the switch to whole-sample taps when it settles, leave no jump in the tail");
  }
  // Upgraded PlateReverb (#2): Room is true-stereo and decoupled from bypassed
  // Plate settings, 120 Hz pre-wet HPF trims palm-mute mud, and legacy A/B mode works.
  {
    const double testRate = 48000.0;
    const size_t count = static_cast<size_t>(testRate * 0.5);
    auto runRoom = [&](float sizePct, float dampPct, float predelayMs, bool plateOn) {
      std::vector<float> l = impulse(count), r(count, 0.0f);
      NAMRig::PlateReverb rev;
      rev.initialize(testRate);
      rev.process(l.data(), r.data(), count, 100.0f, 0.0f, 50.0f,
                  sizePct, dampPct, predelayMs, true, plateOn, true);
      l[0] = 0.0f;
      return std::make_pair(l, r);
    };
    const auto [roomA_L, roomA_R] = runRoom(10.0f, 0.0f, 10.0f, false);
    const auto [roomB_L, roomB_R] = runRoom(95.0f, 100.0f, 10.0f, false);
    check(roomA_L == roomB_L && roomA_R == roomB_R,
          "Upgraded Room early reflections are 100% independent of bypassed Plate Size/Damping");
    const double eLeft = energy(roomA_L, 0, count);
    const double eRight = energy(roomA_R, 0, count);
    check(eLeft > eRight * 2.5 && eRight > 1.0e-5,
          "Upgraded Room preserves true-stereo L>R localization with natural opposite-wall cross-reflections");

    // Pre-wet 120 Hz HPF + tank 55 Hz HPF attenuates 65 Hz palm-mute boom vs 1 kHz.
    auto wetGainRatio = [&](double hz) {
      const size_t n = static_cast<size_t>(testRate * 1.0);
      auto dry = tone(n, testRate, hz);
      auto l = dry, r = dry;
      NAMRig::PlateReverb rev;
      rev.initialize(testRate);
      rev.process(l.data(), r.data(), n, 80.0f, 80.0f, 60.0f, 50.0f, 20.0f, 0.0f, true, true, true);
      double wetSq = 0.0, drySq = 0.0;
      for (size_t i = n / 2; i < n; ++i) {
        const double w = l[i] - dry[i];
        wetSq += w * w;
        drySq += static_cast<double>(dry[i]) * dry[i];
      }
      return wetSq / std::max(1.0e-12, drySq);
    };
    check(wetGainRatio(65.0) < wetGainRatio(1000.0) * 0.45,
          "Upgraded PlateReverb low-cut suppresses 65 Hz palm-mute mud relative to 1 kHz");

    // Legacy A/B fallback remains finite and bit-exact when bypassed.
    auto legL = impulse(4096), legR = impulse(4096);
    NAMRig::PlateReverb leg;
    leg.initialize(testRate);
    leg.process(legL.data(), legR.data(), legL.size(), 60.0f, 60.0f, 70.0f, 50.0f, 40.0f, 10.0f, true, true, false);
    check(allFinite(legL) && allFinite(legR) && energy(legL, 100, 4096) > 1.0e-5,
          "PlateReverb legacy A/B mode remains operational");
  }

  // HeadphoneMonitor: bit-exact Off, head-shadowed crossfeed, <25 ms Haas fusion
  // with centered sub-bass, open-back vs closed-back curves, and click-free A/B.
  {
    using HM = NAMRig::HeadphoneMonitor;
    for (double sr : {44100.0, 48000.0, 96000.0, 192000.0}) {
      HM mon;
      mon.initialize(sr);
      mon.setMode(HM::kOff);
      auto dryL = tone(2048, sr, 440.0), dryR = tone(2048, sr, 660.0);
      auto l = dryL, r = dryR;
      mon.process(l.data(), r.data(), static_cast<uint32_t>(l.size()));
      check(l == dryL && r == dryR && !mon.isActiveOrFading(),
            "HeadphoneMonitor kOff is bit-exact passthrough");
    }

    const double sr = 96000.0;
    // 1. Hard-panned Left crossfeeds into Right ear with head-shadow (<1.85 kHz > 6 kHz).
    auto crossRatio = [&](double hz) {
      const size_t n = static_cast<size_t>(sr * 0.25);
      auto l = tone(n, sr, hz);
      std::vector<float> r(n, 0.0f);
      HM mon;
      mon.initialize(sr);
      mon.setMode(HM::kOpenBackNearfield);
      mon.process(l.data(), r.data(), static_cast<uint32_t>(n));
      return energy(r, n / 2, n) / std::max(1.0e-12, energy(l, n / 2, n));
    };
    const double xfeed300 = crossRatio(300.0);
    const double xfeed6k = crossRatio(6000.0);
    check(xfeed300 > 0.02 && xfeed300 > xfeed6k * 2.5,
          "HeadphoneMonitor crossfeeds hard-panned audio with natural head-shadow above 1.85 kHz");

    // 2. Impulse through Amp-in-Room finishes Haas reflections rapidly (>45 dB down by 35 ms, zero tail).
    {
      const size_t n = static_cast<size_t>(sr * 0.12);
      auto warmupL = std::vector<float>(4096, 0.0f), warmupR = warmupL;
      HM mon;
      mon.initialize(sr);
      mon.setMode(HM::kOpenBackAmpInRoom);
      mon.process(warmupL.data(), warmupR.data(), 4096);
      auto impL = impulse(n), impR = impulse(n);
      mon.process(impL.data(), impR.data(), static_cast<uint32_t>(n));
      const size_t tailStart = static_cast<size_t>(sr * 0.035);
      const double earlyTotal = energy(impL, 0, tailStart) + energy(impR, 0, tailStart);
      const double lateTotal = energy(impL, tailStart, n) + energy(impR, tailStart, n);
      const double earlySideE = [&]() {
        double s = 0.0;
        for (size_t i = 0; i < tailStart; ++i) {
          const double d = 0.5 * (static_cast<double>(impL[i]) - impR[i]);
          s += d * d;
        }
        return s;
      }();
      check(earlySideE > 1.0e-4 && lateTotal < earlyTotal * 3.0e-5,
            "HeadphoneMonitor Haas externalization decorrelates mono within <35 ms (>45 dB decay, zero tail)");
    }

    // 3. Spectral curves: Open-Back lifts 65 Hz boundary thump while Closed-Back stays tight;
    //    all active modes soften 3.65 kHz ear-canal glare and 10 kHz fizz relative to ~1 kHz band.
    auto bandGainDb = [&](int mode, std::initializer_list<double> freqs) {
      double accDb = 0.0;
      for (double hz : freqs) {
        const size_t n = static_cast<size_t>(sr * 0.25);
        auto dry = tone(n, sr, hz);
        auto l = dry, r = dry;
        HM mon;
        mon.initialize(sr);
        mon.setMode(mode);
        mon.process(l.data(), r.data(), static_cast<uint32_t>(n));
        const double inE = energy(dry, n / 2, n);
        const double outE = 0.5 * (energy(l, n / 2, n) + energy(r, n / 2, n));
        accDb += 10.0 * std::log10(std::max(1.0e-18, outE) / std::max(1.0e-18, inE));
      }
      return accDb / static_cast<double>(freqs.size());
    };
    const auto midRef = {820.0, 1000.0, 1220.0};
    const double nfMid = bandGainDb(HM::kOpenBackNearfield, midRef);
    const double airMid = bandGainDb(HM::kOpenBackAmpInRoom, midRef);
    const double cbMid = bandGainDb(HM::kClosedBackIem, midRef);
    const double nf65 = bandGainDb(HM::kOpenBackNearfield, {58.0, 68.0, 78.0}) - nfMid;
    const double air65 = bandGainDb(HM::kOpenBackAmpInRoom, {58.0, 68.0, 78.0}) - airMid;
    const double cb65 = bandGainDb(HM::kClosedBackIem, {58.0, 68.0, 78.0}) - cbMid;
    const double nf3k6 = bandGainDb(HM::kOpenBackNearfield, {3450.0, 3650.0, 3850.0}) - nfMid;
    const double nf10k = bandGainDb(HM::kOpenBackNearfield, {9000.0, 10500.0, 12000.0}) - nfMid;
    check(nf65 > 1.8 && air65 > nf65 && std::fabs(cb65) < 0.9,
          "Open-Back modes restore 65 Hz speaker-boundary thump while Closed-Back/IEM stays flat in subs");
    check(nf3k6 < -1.0 && nf10k < -1.2,
          "HeadphoneMonitor relaxes 3.65 kHz ear-canal glare and >7 kHz close-mic air");

    // 4. Click-free live cycling across all modes and return to bit-exact kOff.
    {
      HM mon;
      mon.initialize(48000.0);
      const size_t block = 128;
      const int seq[] = {HM::kOff, HM::kOpenBackNearfield, HM::kOpenBackAmpInRoom,
                         HM::kClosedBackIem, HM::kOff};
      float prev = 0.0f, worstStep = 0.0f;
      bool okFinite = true;
      size_t sampleIdx = 0;
      for (int m : seq) {
        mon.setMode(m);
        for (int b = 0; b < 40; ++b) {
          std::vector<float> l(block), r(block);
          for (size_t i = 0; i < block; ++i, ++sampleIdx) {
            const float s = 0.25f * std::sin(static_cast<float>(2.0 * kPi * 330.0 * sampleIdx / 48000.0));
            l[i] = r[i] = s;
          }
          mon.process(l.data(), r.data(), block);
          for (size_t i = 0; i < block; ++i) {
            if (!std::isfinite(l[i]) || !std::isfinite(r[i])) okFinite = false;
            if (sampleIdx > 10) worstStep = std::max(worstStep, std::fabs(l[i] - prev));
            prev = l[i];
          }
        }
      }
      auto postL = tone(512, 48000.0, 440.0), postR = postL;
      auto ref = postL;
      mon.process(postL.data(), postR.data(), 512);
      check(okFinite && worstStep < 0.05f && postL == ref && postR == ref,
            "HeadphoneMonitor cycles live across all modes click-free and settles back to bit-exact Off");
    }
  }

  std::printf(failures ? "\nFAILED (%d)\n" : "\nALL PASSED (0 failures)\n",
              failures);
  return failures ? 1 : 0;
}
