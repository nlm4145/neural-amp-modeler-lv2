#include "oversample.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "dsp_accel.h"

namespace NAMRig {

// ---- prototypes, computed once at static initialization ----
static double besselI0(double x) {
  double sum = 1.0, term = 1.0;
  for (int k = 1; k < 100; ++k) {
    term *= (x / (2.0 * k)) * (x / (2.0 * k));
    sum += term;
    if (term < 1e-18 * sum) break;
  }
  return sum;
}

struct StageKernel {
  size_t K = 12;          // prototype length N = 4*K - 1, half = 2*K - 1
  bool isHalfBand = true; // true: E is center impulse; false: full dual-branch
  float proto[119] = {};  // full N-tap symmetric prototype (sum = 1.0)
  float P[60] = {};       // 2 * proto[even indices] (2*K taps, odd offsets, sum = 1.0)
  float E[59] = {};       // 2 * proto[odd indices]  (2*K - 1 taps, even offsets, sum = 1.0)

  void initHalfBand(size_t kVal, double beta) noexcept {
    K = kVal;
    isHalfBand = true;
    const int n = static_cast<int>(4 * K - 1);
    const int half = static_cast<int>(2 * K - 1);
    constexpr double kPi = 3.14159265358979323846;
    const double i0b = besselI0(beta);
    double h[119] = {};
    for (int i = 0; i < n; ++i) {
      const double m = static_cast<double>(i - half);
      const double r = m / static_cast<double>(half);
      const double w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
      const double sinc = m == 0.0 ? 1.0 : std::sin(kPi * 0.5 * m) / (kPi * 0.5 * m);
      h[i] = 0.5 * sinc * w;
    }
    h[half] = 0.5;
    double oddSum = 0.0;
    for (int i = 0; i < n; ++i)
      if ((i - half) % 2 != 0) oddSum += h[i];
    const double scale = 0.5 / oddSum;
    for (int i = 0; i < n; ++i)
      if ((i - half) % 2 != 0) h[i] *= scale;
    for (int i = 0; i < n; ++i) proto[i] = static_cast<float>(h[i]);
    for (size_t j = 0; j < 2 * K; ++j) P[j] = static_cast<float>(2.0 * h[2 * j]);
    std::memset(E, 0, sizeof(E));
    E[K - 1] = 1.0f;
  }

  void initNyquistLowPass(size_t kVal, double fcNorm2x, double beta) noexcept {
    K = kVal;
    isHalfBand = false;
    const int n = static_cast<int>(4 * K - 1);
    const int half = static_cast<int>(2 * K - 1);
    constexpr double kPi = 3.14159265358979323846;
    const double i0b = besselI0(beta);
    double h[119] = {};
    for (int i = 0; i < n; ++i) {
      const double m = static_cast<double>(i - half);
      const double r = m / static_cast<double>(half);
      const double w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0b;
      const double x = 2.0 * fcNorm2x * m;
      const double sinc = (m == 0.0 ? 1.0 : std::sin(kPi * x) / (kPi * x)) * (2.0 * fcNorm2x);
      h[i] = sinc * w;
    }
    // Normalize both polyphase branches independently to 0.5 so both phases
    // have exact unity DC gain (zero Nyquist ripple on DC / low-frequency content).
    double oddOffsetSum = 0.0, evenOffsetSum = 0.0;
    for (size_t j = 0; j < 2 * K; ++j) oddOffsetSum += h[2 * j];
    for (size_t j = 0; j < 2 * K - 1; ++j) evenOffsetSum += h[2 * j + 1];
    const double oddScale = 0.5 / oddOffsetSum;
    const double evenScale = 0.5 / evenOffsetSum;
    for (size_t j = 0; j < 2 * K; ++j) {
      h[2 * j] *= oddScale;
      P[j] = static_cast<float>(2.0 * h[2 * j]);
    }
    for (size_t j = 0; j < 2 * K - 1; ++j) {
      h[2 * j + 1] *= evenScale;
      E[j] = static_cast<float>(2.0 * h[2 * j + 1]);
    }
    for (int i = 0; i < n; ++i) proto[i] = static_cast<float>(h[i]);
  }
};

struct CascadeBank {
  StageKernel stages[kOversampleCascadeLevels + 1];
  CascadeBank() {
    // Graded multi-rate cascade (levels 0..4):
    // Level 0: 119-tap Nyquist-stopband low-pass (~89 dB @ 24 kHz, >99 dB >= 28 kHz)
    stages[0].initNyquistLowPass(30, 21700.0 / 96000.0, 8.85);
    // Levels 1..4: progressively shorter Kaiser half-bands exploiting wide transition bands
    stages[1].initHalfBand(8, 9.0);  // 31-tap (16-tap odd branch, >90 dB)
    stages[2].initHalfBand(6, 9.0);  // 23-tap (12-tap odd branch, >94 dB)
    stages[3].initHalfBand(5, 8.8);  // 19-tap (10-tap odd branch, >92 dB)
    stages[4].initHalfBand(4, 8.6);  // 15-tap ( 8-tap odd branch, >89 dB)
    // Legacy/standalone default stage (index 5): 47-tap Kaiser half-band
    stages[kDefaultHalfBandStage].initHalfBand(12, 9.0);
  }
};

static const CascadeBank gBank;
const float* halfBandProto() { return gBank.stages[kDefaultHalfBandStage].proto; }
const float* halfBandInterp() { return gBank.stages[kDefaultHalfBandStage].P; }

const float* cascadeStageProto(size_t level, size_t* outLength) noexcept {
  const size_t idx = level < kOversampleCascadeLevels ? level : (kOversampleCascadeLevels - 1);
  if (outLength) *outLength = 4 * gBank.stages[idx].K - 1;
  return gBank.stages[idx].proto;
}

static inline void runBranchConv(const float* sig, const float* filt, float* dst,
                                 size_t resultLen, size_t tapCount) noexcept {
  if (tapCount == 24) {
    DSP::conv24(sig, filt, dst, resultLen);
  } else {
    DSP::conv(sig, filt, dst, resultLen, tapCount);
  }
}

// ---- Up2x ----
// State: hist_ holds the last (2*K - 1) PROVIDED base samples (or zeros at
// stream start). next_ = next base position to emit; provided_ = count provided.
// A position p is emittable when its 2*K-tap window [p-(K-1), p+K] lies fully
// within PROVIDED data [0, provided_).
void Up2x::reset() {
  std::memset(hist_, 0, sizeof(hist_));
  next_ = 0;
  provided_ = 0;
  if (!scratch_) scratch_ = new float[scratchSize_];  // host thread only
}

size_t Up2x::process(const float* in, size_t n, float* out) {
  const StageKernel& st = gBank.stages[stageIndex_ <= kDefaultHalfBandStage
                                           ? stageIndex_
                                           : kDefaultHalfBandStage];
  const size_t K = st.K;
  const size_t kHist = 2 * K - 1;
  const size_t total = kHist + n;
  const size_t need = st.isHalfBand ? (total + n) : (total + 2 * n);
  if (need > scratchSize_) return 0;  // block larger than promised
  float* scr = scratch_;
  std::memcpy(scr, hist_, kHist * sizeof(float));
  std::memcpy(scr + kHist, in, n * sizeof(float));

  const long base = static_cast<long>(provided_) - static_cast<long>(kHist);
  long p = static_cast<long>(next_);
  const long pMin = base + static_cast<long>(K - 1);
  if (p < pMin) p = pMin;
  const long pEnd = base + static_cast<long>(total) - static_cast<long>(K + 1);
  size_t m = 0;
  if (pEnd >= p) m = static_cast<size_t>(pEnd - p + 1);
  if (m > 0) {
    const size_t j0 = static_cast<size_t>((p - static_cast<long>(K - 1)) - base);
    float* dstOdd = scr + total;
    runBranchConv(scr + j0, st.P, dstOdd, m, 2 * K);
    if (st.isHalfBand) {
      const float* pass = scr + j0 + (K - 1);
      for (size_t i = 0; i < m; ++i) {
        out[2 * i] = pass[i];
        out[2 * i + 1] = dstOdd[i];
      }
    } else {
      float* dstEven = dstOdd + m;
      runBranchConv(scr + j0, st.E, dstEven, m, 2 * K - 1);
      for (size_t i = 0; i < m; ++i) {
        out[2 * i] = dstEven[i];
        out[2 * i + 1] = dstOdd[i];
      }
    }
  }
  next_ = static_cast<size_t>(p + static_cast<long>(m));
  provided_ += n;
  if (total >= kHist)
    std::memcpy(hist_, scr + total - kHist, kHist * sizeof(float));
  else
    std::memcpy(hist_, scr, total * sizeof(float));
  return 2 * m;
}

// ---- Down2x ----
// State: hist_ holds the last (4*K - 2) PROVIDED 2x samples. Output positions
// are even absolute 2x indices whose (4*K - 1)-tap window [a-half, a+half]
// lies fully in provided data.
void Down2x::reset() {
  std::memset(hist_, 0, sizeof(hist_));
  consumed_ = 0;
  emitted_ = 0;
  if (!scratch_) scratch_ = new float[scratchSize_];  // host thread only
}

size_t Down2x::process(const float* in, size_t n, float* out) {
  const StageKernel& st = gBank.stages[stageIndex_ <= kDefaultHalfBandStage
                                           ? stageIndex_
                                           : kDefaultHalfBandStage];
  const size_t K = st.K;
  const size_t half = 2 * K - 1;
  const size_t kHist = 4 * K - 2;
  const size_t total = kHist + n;
  if (kHist + 3 * n + 256 > scratchSize_) return 0;
  float* scr = scratch_;
  std::memcpy(scr, hist_, kHist * sizeof(float));
  std::memcpy(scr + kHist, in, n * sizeof(float));
  scr[total] = 0.0f;  // clean guard float for ctoz trailing pair read

  const long base = static_cast<long>(consumed_) - static_cast<long>(kHist);
  long a = 2 * static_cast<long>(emitted_);
  const long aMin = base + static_cast<long>(half);
  if (a < aMin) a = aMin + ((aMin - a) & 1);
  const long aEnd = base + static_cast<long>(total) - static_cast<long>(half + 1);
  size_t m = 0;
  if (aEnd >= a) m = static_cast<size_t>((aEnd - a) / 2 + 1);
  if (m > 0) {
    const size_t j0 = static_cast<size_t>((a - static_cast<long>(half)) - base);
    float* dstOdd = scr + total + 2;
    if (st.isHalfBand) {
      float* oddB = dstOdd + m;
      float* evenB = oddB + (m + half);
      DSP::deinterleave(scr + j0, oddB, evenB, m + half);
      runBranchConv(oddB, st.P, dstOdd, m, 2 * K);
      const float* center = evenB + (K - 1);
      for (size_t i = 0; i < m; ++i) out[i] = 0.5f * (center[i] + dstOdd[i]);
    } else {
      float* dstEven = dstOdd + m;
      float* oddB = dstEven + m;
      float* evenB = oddB + (m + half);
      DSP::deinterleave(scr + j0, oddB, evenB, m + half);
      runBranchConv(oddB, st.P, dstOdd, m, 2 * K);
      runBranchConv(evenB, st.E, dstEven, m, 2 * K - 1);
      for (size_t i = 0; i < m; ++i) out[i] = 0.5f * (dstEven[i] + dstOdd[i]);
    }
  }
  emitted_ += m;
  consumed_ += n;
  if (total >= kHist)
    std::memcpy(hist_, scr + total - kHist, kHist * sizeof(float));
  else
    std::memcpy(hist_, scr, total * sizeof(float));
  return m;
}

}  // namespace NAMRig
