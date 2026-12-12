#pragma once

// Thread de disco (seção 3 e 5): pré-lê o áudio de cada clip ativo num ring
// de 2 s. A thread de áudio só lê dos rings.

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "audio/clip_stream.h"

namespace naar::audio {

struct StreamRequest {
  std::uint64_t key = 0;   // id do clip
  std::string path;        // UTF-8
  int stream = 0;          // n-ésimo fluxo de áudio
  std::int64_t start = 0;  // timeline, amostras na taxa do motor
  std::int64_t end = 0;
  std::int64_t sourceOffset = 0;  // quadros na taxa do motor

  friend bool operator==(const StreamRequest&, const StreamRequest&) = default;
};

class DiskStreamer {
 public:
  // Duração de cada ring.
  static constexpr double kRingSeconds = 2.0;
  // Pré-carga antes de o transporte andar.
  static constexpr double kPreloadSeconds = 0.5;
  // Arquivos mais curtos que isso ficam inteiros na RAM.
  static constexpr double kInMemorySeconds = 10.0;

  explicit DiskStreamer(EngineClock& clock);
  ~DiskStreamer();
  DiskStreamer(const DiskStreamer&) = delete;
  DiskStreamer& operator=(const DiskStreamer&) = delete;

  void start(int sampleRate);
  void stop();
  bool running() const noexcept { return thread_.joinable(); }
  int sampleRate() const noexcept { return rate_; }

  // Novo conjunto de clips (thread da interface). Devolve um ring por pedido,
  // na mesma ordem. Pedidos iguais aos anteriores reaproveitam o ring.
  std::vector<std::shared_ptr<ClipStream>> setClips(std::vector<StreamRequest> requests);

  // Nova época na posição `origin`. A thread de disco espera o motor adotar a
  // época (EngineClock::epoch) antes de recomeçar os rings.
  void locate(std::uint32_t epoch, std::int64_t origin, LoopRange loop);

  bool ready(std::uint32_t epoch) const noexcept {
    return clock_.readyEpoch.load(std::memory_order_acquire) == epoch;
  }

  std::uint64_t openErrors() const noexcept { return openErrors_.load(); }

 private:
  struct MemAudio;
  struct Entry;

  void run();
  void applyPending();
  bool soundsWithin(const StreamRequest& r, std::int64_t ka, std::int64_t kb) const;
  void produce(Entry& e, std::int64_t frames);
  void fillFromSource(Entry& e, std::int64_t sourceFrame, float* l, float* r, int n);
  std::shared_ptr<MemAudio> memoryAudio(const StreamRequest& r);

  EngineClock& clock_;
  int rate_ = 48000;
  std::thread thread_;

  // Entre a interface e a thread de disco.
  std::mutex mutex_;
  std::condition_variable wake_;
  bool quit_ = false;
  std::optional<std::vector<std::pair<StreamRequest, std::shared_ptr<ClipStream>>>> pendingClips_;
  struct Locate {
    std::uint32_t epoch = 0;
    PlaybackMap map;
  };
  std::optional<Locate> pendingLocate_;
  // Rings já entregues (thread da interface), para reaproveitar.
  std::vector<std::pair<StreamRequest, std::shared_ptr<ClipStream>>> uiStreams_;

  // Só da thread de disco.
  std::vector<std::unique_ptr<Entry>> entries_;
  std::vector<std::pair<std::string, std::weak_ptr<MemAudio>>> memory_;
  std::uint32_t epoch_ = 0;
  PlaybackMap map_;
  std::atomic<std::uint64_t> openErrors_{0};
};

}  // namespace naar::audio
