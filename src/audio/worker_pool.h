#pragma once

// Workers de áudio (seção 3): núcleos − 2 threads (no máximo 8; D-042) em MMCSS "Pro Audio" que
// processam trilhas independentes em paralelo dentro do bloco.
//
// A thread de áudio publica um trabalho e acorda os workers com
// WakeByAddressAll (não bloqueia nem trava lock; D-036), participa do
// trabalho e espera o fim girando. Um worker gira um pouco depois de cada
// trabalho e então dorme em WaitOnAddress.

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace naar::audio {

class WorkerPool {
 public:
  using Task = void (*)(void* context, int index) noexcept;

  WorkerPool() = default;
  ~WorkerPool();
  WorkerPool(const WorkerPool&) = delete;
  WorkerPool& operator=(const WorkerPool&) = delete;

  // Núcleos lógicos − 2, entre 0 (tudo na thread de áudio) e 8.
  static int defaultThreads();

  void start(int threads);
  void stop();
  int threads() const noexcept { return static_cast<int>(threads_.size()); }

  // Thread de áudio: executa task(context, i) para i em [0, count). Volta
  // quando todos terminaram.
  void run(int count, Task task, void* context) noexcept;

 private:
  struct Job {
    std::atomic<Task> task{nullptr};
    std::atomic<void*> context{nullptr};
    std::atomic<int> count{0};
  };

  void workerLoop();
  // Pega e executa índices do trabalho atual. Devolve quando não há mais.
  void work() noexcept;

  std::vector<std::thread> threads_;
  // (geração << 32) | próximo índice: um worker só consegue pegar um índice
  // da geração cujos dados leu (ver work()).
  std::atomic<std::uint64_t> state_{0};
  // Duas posições alternadas: a de uma geração só é reescrita duas gerações
  // depois, quando ninguém mais consegue pegar índice dela.
  Job jobs_[2];
  std::atomic<int> remaining_{0};
  std::atomic<std::uint32_t> wake_{0};
  std::atomic<bool> quit_{false};
  std::uint32_t generation_ = 0;  // só a thread de áudio
};

}  // namespace naar::audio
