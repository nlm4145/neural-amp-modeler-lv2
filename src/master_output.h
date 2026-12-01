#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "amp_engine_mode.h"

namespace NAMRig {

// Final stereo utility. No lookahead, makeup gain, allocation, or added latency.
// Ceiling 0 means OFF, not a 0 dBFS limiter. Neutral skips all sample writes.
// When EngineMode::kUpgradeCabMasterAndDither is active, peak detection evaluates
// 4x causal 4-point Lagrange inter-sample peaks (ISP) across a persistent 4-sample
// history so reconstructed DAC / codec overs (+1..3 dB) are caught with zero latency.
class MasterOutput {
  float limiterGain = 1.0f;
  float slowGr = 0.0f;
  float balanceState = 0.0f;
  float release = 0.0f, fastRelease = 0.0f, slowRelease = 0.0f;
  float grAtt = 0.0f, grRel = 0.0f;
  float balanceCoeff = 1.0f;
  float meterDb = 0.0f;
  double rate = 48000.0;
  std::array<float, 3> histL{}, histR{};
  bool ispPrimed = false;

  static float estimateTruePeak(float x0, const std::array<float, 3>& h) noexcept {
    const float x1 = h[0], x2 = h[1], x3 = h[2];
    float peak = std::fabs(x0);
    // Centered cubic midpoint between x2 and x1, plus 3 causal 4-point Lagrange
    // sub-sample positions (u = 2.25, 2.50, 2.75) between x1 and x0.
    // Every kernel sums to exact 1.0 on DC so constant signals have zero overshoot.
    const float cMid = -0.0625f * (x3 + x0) + 0.5625f * (x2 + x1);
    const float p25 = 0.0390625f * x3 - 0.2109375f * x2 + 1.0546875f * x1 + 0.1171875f * x0;
    const float p50 = 0.0625f * x3 - 0.3125f * x2 + 0.9375f * x1 + 0.3125f * x0;
    const float p75 = 0.0546875f * x3 - 0.2578125f * x2 + 0.6015625f * x1 + 0.6015625f * x0;
    peak = std::max(peak, std::fabs(cMid));
    peak = std::max(peak, std::fabs(p25));
    peak = std::max(peak, std::fabs(p50));
    peak = std::max(peak, std::fabs(p75));
    return peak;
  }

public:
  void initialize(double sampleRate) {
    rate = std::max(1.0, sampleRate);
    release = static_cast<float>(std::exp(-1.0 / (rate * 0.080)));
    fastRelease = static_cast<float>(std::exp(-1.0 / (rate * 0.018)));
    slowRelease = static_cast<float>(std::exp(-1.0 / (rate * 0.095)));
    grAtt = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.035)));
    grRel = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.080)));
    balanceCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (rate * 0.005)));
    limiterGain = 1.0f;
    slowGr = 0.0f;
    balanceState = meterDb = 0.0f;
    histL = {};
    histR = {};
    ispPrimed = false;
  }

  float process(float* left, float* right, uint32_t count, float ceilingDb, float balance,
                bool enhanced = EngineMode::hasUpgrade(EngineMode::kUpgradeCabMasterAndDither)) {
    ceilingDb = std::isfinite(ceilingDb) ? std::clamp(ceilingDb, -24.0f, 0.0f) : 0.0f;
    balance = std::isfinite(balance) ? std::clamp(balance, -100.0f, 100.0f) * 0.01f : 0.0f;
    const bool limiting = ceilingDb < 0.0f;
    // Returning either control to neutral immediately removes its history too.
    if (!limiting) {
      limiterGain = 1.0f;
      slowGr = 0.0f;
      ispPrimed = false;
      histL = {};
      histR = {};
    }
    if (balance == 0.0f) balanceState = 0.0f;
    if (!limiting && balance == 0.0f) { meterDb = 0.0f; return 0.0f; }
    const float ceiling = limiting ? std::pow(10.0f, ceilingDb * 0.05f) : 1.0f;
    float minimumGain = 1.0f;
    for (uint32_t i = 0; i < count; ++i) {
      if (balance != 0.0f) {
        balanceState += (balance - balanceState) * balanceCoeff;
        if (std::fabs(balance - balanceState) < 1e-4f) balanceState = balance;
        // Balance attenuates one channel; it never boosts the other.
        if (balanceState > 0.0f) left[i] *= 1.0f - balanceState;
        else if (balanceState < 0.0f) right[i] *= 1.0f + balanceState;
      }
      if (limiting) {
        const float curL = left[i], curR = right[i];
        float peak = std::max(std::fabs(curL), std::fabs(curR));
        float relCoeff = release;
        if (enhanced) {
          if (!ispPrimed) {
            histL = {curL, curL, curL};
            histR = {curR, curR, curR};
            ispPrimed = true;
          }
          peak = std::max(estimateTruePeak(curL, histL), estimateTruePeak(curR, histR));
          histL = {curL, histL[0], histL[1]};
          histR = {curR, histR[0], histR[1]};
          const float sustainMix = std::clamp(slowGr * 5.0f, 0.0f, 1.0f);
          relCoeff = fastRelease + sustainMix * (slowRelease - fastRelease);
        }
        const float required = peak > ceiling ? ceiling / peak : 1.0f;
        limiterGain = std::min(required, 1.0f - (1.0f - limiterGain) * relCoeff);
        if (enhanced) {
          const float grNow = 1.0f - limiterGain;
          slowGr += (grNow - slowGr) * (grNow > slowGr ? grAtt : grRel);
        }
        minimumGain = std::min(minimumGain, limiterGain);
        if (limiterGain < 1.0f) {
          left[i] *= limiterGain;
          right[i] *= limiterGain;
        }
      }
    }
    const float reduction = -20.0f * std::log10(std::max(minimumGain, 1e-12f));
    meterDb = limiting ? std::max(reduction, meterDb - static_cast<float>(24.0 * count / rate)) : 0.0f;
    return meterDb;
  }
};
} // namespace NAMRig
