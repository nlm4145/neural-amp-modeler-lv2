#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <NeuralAudio/PolyphaseModel.h>
#include <NeuralAudio/CompositeModel.h>
#include "cabinet_worker.h"

namespace NAMRig {

// One audio callback owns this pool. Start/stop only with audio stopped.
// Reuses the workgroup, deadline, fenv and completion guarantees of CabinetWorker.
class PolyphaseWorker final : public NeuralAudio::PolyphaseModel::Executor {
 public:
  static constexpr size_t kMaxHelpers = 7;

  // Short blocks can still contain substantial work when many independent
  // phases are grouped per thread. Keep tiny phase blocks serial, require at
  // least 64 native-rate samples per range below the 32-sample cutoff, and
  // keep <= 16-phase jobs (True 8x) on a single 4-core P-cluster while letting
  // True 16x (32 phases) and True 32x (64 phases) span all available helpers.
  static size_t helpersFor(size_t available, size_t phases, size_t samples) noexcept {
    if (phases < 2 || samples < 16) return 0;
    const size_t limit = std::min({available, kMaxHelpers, phases - 1});
    size_t want = limit;
    if (samples < 32) {
      const size_t phasesPerRange = (64 + samples - 1) / samples;
      const size_t ranges = phases / phasesPerRange;
      want = ranges > 1 ? std::min(limit, ranges - 1) : 0;
    }
    if (want > 3 && phases <= 16) {
      want = 3;
    }
    return want;
  }

  bool start(void* workgroup, double periodSeconds, size_t helperCount) noexcept {
#if defined(__APPLE__) || defined(_WIN32)
    if (helperCount_ != 0) return false;
    const size_t requested = std::min(helperCount, kMaxHelpers);
    for (; helperCount_ < requested; ++helperCount_)
      if (!workers_[helperCount_].start(workgroup, periodSeconds)) break;
    return helperCount_ != 0;
#else
    return false;
#endif
  }

  void stop() noexcept {
#if defined(__APPLE__) || defined(_WIN32)
    for (auto& worker : workers_) worker.stop();
#endif
    helperCount_ = 0;
    deadline_ = 0;
  }

  size_t helperCount() const noexcept { return helperCount_; }
  void setActiveHelperLimit(size_t limit) noexcept {
    activeHelperLimit_.store(std::min(limit, kMaxHelpers), std::memory_order_relaxed);
  }
  size_t activeHelperLimit() const noexcept {
    return activeHelperLimit_.load(std::memory_order_relaxed);
  }
  size_t effectiveHelperCount() const noexcept {
    return std::min(helperCount_, activeHelperLimit_.load(std::memory_order_relaxed));
  }
  void setDeadline(uint64_t deadline) noexcept { deadline_ = deadline; }

  void process(NeuralAudio::NeuralModel* model, float* input, float* output,
               size_t count) noexcept {
    auto* current = model;
    // Packed A2 models select a child graph by quality. Resolve once before
    // dispatch; neither selection nor graph ownership changes during this call.
    while (auto* composite = dynamic_cast<NeuralAudio::CompositeModel*>(current)) {
      current = composite->GetCurrentModel();
      if (!current) break;
    }
    if (auto* poly = dynamic_cast<NeuralAudio::PolyphaseModel*>(current))
      poly->ProcessWithExecutor(input, output, count, this);
    else
      model->Process(input, output, count);
  }

  void execute(void (*process)(void*, size_t, size_t) noexcept, void* context,
               size_t phaseCount, size_t minimumPhaseSamples) noexcept override {
    if (phaseCount == 0) return;
#if defined(__APPLE__) || defined(_WIN32)
    const size_t available =
        std::min(helperCount_, activeHelperLimit_.load(std::memory_order_relaxed));
    const size_t helpers = helpersFor(available, phaseCount, minimumPhaseSamples);
    if (helpers == 0) {
      process(context, 0, phaseCount);
      return;
    }

    // Even-phase (128-byte cache-line disjoint at >= 16 samples/phase) + wakeup-skewed
    // contiguous partitioning:
    //  - Pairing phases (unit = 2) keeps adjacent 64-byte phase scratch slices off shared
    //    128-byte Apple Silicon L1/L2 cache lines while preserving sequential prefetching.
    //  - Remainder pairs go to the already-awake caller and earliest-signaled helpers so
    //    later-signaled cross-cluster helpers run smaller slices that absorb wakeup latency.
    struct alignas(128) Job {
      void (*process)(void*, size_t, size_t) noexcept;
      void* context;
      size_t begin, end;
      bool published;
    };
    std::array<Job, kMaxHelpers> jobs{};
    const size_t workers = helpers + 1;
    const size_t unit = (phaseCount >= 2 * workers && (phaseCount & 1u) == 0u) ? 2u : 1u;
    const size_t units = phaseCount / unit;
    const size_t baseUnits = units / workers;
    const size_t remUnits = units % workers;

    const size_t callerEnd = (baseUnits + (remUnits > 0 ? 1u : 0u)) * unit;
    size_t cursor = callerEnd;
    for (size_t i = 0; i < helpers; ++i) {
      const size_t u = baseUnits + ((i + 1 < remUnits) ? 1u : 0u);
      const size_t next = (i + 1 == helpers) ? phaseCount : (cursor + u * unit);
      auto& job = jobs[i];
      job = {process, context, cursor, next, false};
      cursor = next;
      // The deadline only gates admission here. Several stages submit per
      // callback with shrinking deadlines; a fixed helper constraint avoids a
      // thread_policy_set kernel call on every submission.
      job.published = workers_[i].submitFixedConstraint([](void* ctx) noexcept {
        auto& j = *static_cast<Job*>(ctx);
        j.process(j.context, j.begin, j.end);
      }, &job, deadline_);
    }

    process(context, 0, callerEnd);

    for (size_t i = 0; i < helpers; ++i) {
      auto& job = jobs[i];
      // Rejected jobs were never published. Never retry stateful DSP after a
      // successful submit, even if its completion misses the audio deadline.
      if (!job.published) process(context, job.begin, job.end);
    }
    for (size_t i = 0; i < helpers; ++i)
      if (jobs[i].published) workers_[i].wait();
#else
    process(context, 0, phaseCount);
#endif
  }

 private:
#if defined(__APPLE__) || defined(_WIN32)
  std::array<CabinetWorker, kMaxHelpers> workers_;
#endif
  size_t helperCount_ = 0;
  std::atomic<size_t> activeHelperLimit_{kMaxHelpers};
  uint64_t deadline_ = 0;
};

}  // namespace NAMRig
