#pragma once
// True 2x/4x/8x/16x/32x polyphase FIR oversampling for nonlinear stages.
//
// Standalone / legacy unit-test default (default-constructed Up2x / Down2x):
//   47-tap Kaiser half-band (beta 9.0, ~100 dB stopband, 24-tap odd branch,
//   identity even branch; spec = tests/test_oversample_2x.py).
//
// Graded multi-rate rig cascade (configured via setCascadeLevel(0..4)):
//   - Level 0 (1x <-> 2x): 119-tap dual-branch polyphase Kaiser low-pass
//     (fc = 21.7/96.0, beta = 8.85). Both polyphase branches (60 odd-offset
//     taps, 59 even-offset taps) are normalized to exact unity DC gain and
//     linear phase, reaching ~89 dB stopband attenuation right at base-rate
//     Nyquist (24 kHz at 48k) and >99 dB above 28 kHz (eliminating 18-24 kHz
//     converter imaging into high-gain stages and 24-30 kHz alias foldback).
//   - Level 1 (2x <-> 4x): 31-tap Kaiser half-band (16-tap odd branch, >90 dB).
//   - Level 2 (4x <-> 8x): 23-tap Kaiser half-band (12-tap odd branch, >94 dB).
//   - Level 3 (8x <-> 16x): 19-tap Kaiser half-band (10-tap odd branch, >92 dB).
//   - Level 4 (16x <-> 32x): 15-tap Kaiser half-band (8-tap odd branch, >89 dB).
//
// Real-time safety: process() does no allocation; scratch buffers are
// pre-sized via setMaxBlockSize() (host thread, before audio starts).

#include <cstddef>
#include <cstdint>

namespace NAMRig {

inline constexpr size_t kOversampleCascadeLevels = 5;
inline constexpr size_t kDefaultHalfBandStage = kOversampleCascadeLevels;

// Exact block-size-independent impulse delay (in base-rate frames) of the
// graded True-Nx cascade (setCascadeLevel(0..L-1)).
constexpr uint32_t gradedCascadeLatencyFrames(int factor) noexcept {
  return factor == 2 ? 59u : factor == 4 ? 67u : factor == 8 ? 70u
       : factor == 16 ? 71u : factor == 32 ? 71u : 0u;
}

// Exact block-size-independent holdback (in session frames) of the graded
// DOWN -> UP native-rate cascade (Plugin::runNativeDomain).
constexpr uint32_t gradedNativeLatencyFrames(int decimation) noexcept {
  return decimation == 2 ? 119u : decimation == 4 ? 181u
       : decimation == 8 ? 273u : 0u;
}

class Up2x {
 public:
  static constexpr size_t maxOutput(size_t n) { return 2 * n; }
  void setCascadeLevel(size_t level) noexcept {
    stageIndex_ = level < kOversampleCascadeLevels ? level : (kOversampleCascadeLevels - 1);
  }
  void clearCascadeLevel() noexcept { stageIndex_ = kDefaultHalfBandStage; }
  size_t cascadeLevel() const noexcept { return stageIndex_; }
  void reset();
  // n = the largest input block you will ever feed process(). Must be
  // called before the first process() (and before reset() to size the
  // initial allocation). Scratch holds hist + input + up to two m-sample
  // polyphase branch outputs (even + odd) for batched SIMD convolution.
  void setMaxBlockSize(size_t n) {
    const size_t want = kMaxHist + 3 * n + 64;
    if (want != scratchSize_ || !scratch_) {
      delete[] scratch_;
      scratch_ = new float[want];
      scratchSize_ = want;
    }
  }
  // out must hold 2*n floats. Returns samples written.
  size_t process(const float* in, size_t n, float* out);

 private:
  static constexpr size_t kMaxHist = 59;  // max(2*K - 1) across all stages (K_max = 30)
  float hist_[kMaxHist] = {};
  size_t stageIndex_ = kDefaultHalfBandStage;
  size_t scratchSize_ = kMaxHist + 3 * 8192 + 64;
  // scratch_ is allocated lazily on first setMaxBlockSize/reset (host side);
  // process() never allocates.
  float* scratch_ = nullptr;
  size_t next_ = 0;      // next base position to emit (absolute)
  size_t provided_ = 0;  // base samples provided so far (absolute)
};

class Down2x {
 public:
  static constexpr size_t maxOutput(size_t n2x) { return n2x / 2; }
  void setCascadeLevel(size_t level) noexcept {
    stageIndex_ = level < kOversampleCascadeLevels ? level : (kOversampleCascadeLevels - 1);
  }
  void clearCascadeLevel() noexcept { stageIndex_ = kDefaultHalfBandStage; }
  size_t cascadeLevel() const noexcept { return stageIndex_; }
  void reset();
  // n2x = the largest 2x-rate block you will ever feed process(). Scratch
  // holds hist + input, up to two m-sample branch conv outputs, and the two
  // deinterleaved branches (m + half floats each, m <= n2x/2 + 1).
  void setMaxBlockSize(size_t n2x) {
    const size_t want = kMaxHist + 3 * n2x + 256;
    if (want != scratchSize_ || !scratch_) {
      delete[] scratch_;
      scratch_ = new float[want];
      scratchSize_ = want;
    }
  }
  size_t process(const float* in, size_t n, float* out);

 private:
  static constexpr size_t kMaxHist = 118;  // max(4*K - 2) across all stages (K_max = 30)
  float hist_[kMaxHist] = {};
  size_t stageIndex_ = kDefaultHalfBandStage;
  size_t scratchSize_ = kMaxHist + 3 * 8192 + 256;
  float* scratch_ = nullptr;
  size_t consumed_ = 0;  // absolute 2x samples fed
  size_t emitted_ = 0;   // absolute base positions emitted
};

const float* halfBandProto();
const float* halfBandInterp();
// Full N = 4*K - 1 prototype of graded cascade stage `level` (0..4) and its length.
const float* cascadeStageProto(size_t level, size_t* outLength = nullptr) noexcept;

}  // namespace NAMRig
