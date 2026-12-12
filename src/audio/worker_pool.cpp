#include "audio/worker_pool.h"

#include <windows.h>

#include <avrt.h>

#include <algorithm>

#include "core/cpu_relax.h"
#include "core/rt_check.h"

namespace naar::audio {

namespace {

constexpr std::uint64_t pack(std::uint32_t gen, std::uint32_t next) noexcept {
  return (static_cast<std::uint64_t>(gen) << 32) | next;
}

// Giros antes de dormir: cobre a distância entre dois níveis do mesmo bloco.
// 4000 giros custavam um núcleo inteiro com 30 workers e 32 trilhas (D-042).
constexpr int kSpins = 400;

// Acordar mais threads que isso custa mais do que divide (D-042).
constexpr int kMaxDefaultThreads = 8;

}  // namespace

WorkerPool::~WorkerPool() {
  stop();
}

int WorkerPool::defaultThreads() {
  const unsigned n = std::thread::hardware_concurrency();
  return n > 2 ? std::min(static_cast<int>(n) - 2, kMaxDefaultThreads) : 0;
}

void WorkerPool::start(int threads) {
  stop();
  quit_.store(false);
  for (int i = 0; i < threads; ++i) {
    threads_.emplace_back([this] { workerLoop(); });
  }
}

void WorkerPool::stop() {
  if (threads_.empty()) {
    return;
  }
  quit_.store(true);
  wake_.fetch_add(1, std::memory_order_release);
  WakeByAddressAll(&wake_);
  for (std::thread& t : threads_) {
    t.join();
  }
  threads_.clear();
}

void WorkerPool::work() noexcept {
  for (;;) {
    std::uint64_t s = state_.load(std::memory_order_acquire);
    const auto gen = static_cast<std::uint32_t>(s >> 32);
    const auto index = static_cast<std::uint32_t>(s);
    const Job& job = jobs_[gen & 1];
    const int count = job.count.load(std::memory_order_acquire);
    const Task task = job.task.load(std::memory_order_acquire);
    void* const context = job.context.load(std::memory_order_acquire);
    if (static_cast<int>(index) >= count || task == nullptr) {
      return;
    }
    // Se a geração mudou depois da leitura, o CAS falha e lemos de novo.
    if (state_.compare_exchange_weak(s, s + 1, std::memory_order_acq_rel)) {
      task(context, static_cast<int>(index));
      remaining_.fetch_sub(1, std::memory_order_acq_rel);
    }
  }
}

void WorkerPool::run(int count, Task task, void* context) noexcept {
  if (count <= 0) {
    return;
  }
  if (threads_.empty() || count == 1) {
    for (int i = 0; i < count; ++i) {
      task(context, i);
    }
    return;
  }
  ++generation_;
  Job& job = jobs_[generation_ & 1];
  job.count.store(count, std::memory_order_relaxed);
  job.task.store(task, std::memory_order_relaxed);
  job.context.store(context, std::memory_order_relaxed);
  remaining_.store(count, std::memory_order_relaxed);
  state_.store(pack(generation_, 0), std::memory_order_release);
  wake_.fetch_add(1, std::memory_order_release);
  WakeByAddressAll(&wake_);
  work();
  while (remaining_.load(std::memory_order_acquire) > 0) {
    cpuRelax();
  }
}

void WorkerPool::workerLoop() {
  DWORD taskIndex = 0;
  HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
  SetThreadDescription(GetCurrentThread(), L"NAAR worker de áudio");
  {
    const rt::ScopedRealtimeThread realtime;
    std::uint32_t seen = wake_.load(std::memory_order_acquire);
    while (!quit_.load(std::memory_order_acquire)) {
      work();
      // Gira um pouco esperando o próximo nível; depois dorme.
      bool woke = false;
      for (int i = 0; i < kSpins; ++i) {
        if (wake_.load(std::memory_order_acquire) != seen) {
          woke = true;
          break;
        }
        cpuRelax();
      }
      if (!woke) {
        std::uint32_t expected = seen;
        WaitOnAddress(&wake_, &expected, sizeof(expected), INFINITE);
      }
      seen = wake_.load(std::memory_order_acquire);
    }
  }
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
}

}  // namespace naar::audio
