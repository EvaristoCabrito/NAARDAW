#pragma once

// Motor de áudio (seção 5): executa a cada bloco o grafo compilado, sem
// alocar. A interface troca grafos e manda comandos por filas SPSC; a
// telemetria volta por atômicos.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

#include "audio/clip_stream.h"
#include "audio/graph.h"
#include "audio/worker_pool.h"
#include "core/spsc_queue.h"
#include "platform/audio_device.h"

namespace naar::audio {

enum class ParamKind : std::uint8_t { Volume, Pan, SendLevel };

namespace detail {
struct EngineCommand {
  enum class Type : std::uint8_t { None, Graph, Play, Stop, Locate, Param };
  Type type = Type::None;
  CompiledGraph* graph = nullptr;
  std::uint32_t epoch = 0;
  std::int64_t origin = 0;
  LoopRange loop;
  std::uint64_t track = 0;
  std::uint64_t send = 0;
  ParamKind param = ParamKind::Volume;
  float value = 0.0f;
};
struct EngineNote {
  bool on = false;
  bool allOff = false;
  std::uint8_t note = 0;
  float velocity = 0.0f;
};
}  // namespace detail

class Engine final : public platform::IAudioCallback {
 public:
  Engine();
  ~Engine() override;
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // --- Thread da interface --------------------------------------------------
  // Chamar com o áudio parado. Liga os workers.
  void prepare(double sampleRate, std::uint32_t maxBlock, int workerThreads);
  double sampleRate() const noexcept { return sampleRate_; }
  std::uint32_t maxBlock() const noexcept { return maxBlock_; }
  // true logo antes de IAudioDevice::start(); false logo depois de stop().
  void setStreaming(bool streaming);
  EngineClock& clock() noexcept { return clock_; }

  // O motor assume o grafo no próximo bloco; o anterior volta por
  // takeRetired(). A interface só destrói um grafo devolvido.
  void setGraph(std::unique_ptr<CompiledGraph> graph);
  std::unique_ptr<CompiledGraph> takeRetired();
  // Geração do último grafo entregue (o próximo setGraph() usa esta + 1).
  std::uint64_t requestedGeneration() const noexcept { return requestedGeneration_; }
  std::uint64_t appliedGeneration() const noexcept {
    return appliedGeneration_.load(std::memory_order_acquire);
  }
  // Grafo em uso (a interface lê e zera os medidores). Válido até ser devolvido.
  CompiledGraph* currentGraph() const noexcept { return current_.load(std::memory_order_acquire); }

  // Transporte. play() depois de locate(): o motor espera o disco ficar pronto.
  void locate(std::uint32_t epoch, std::int64_t origin, LoopRange loop);
  void play();
  void stop();
  void setMetronome(bool on) noexcept { metronome_.store(on, std::memory_order_relaxed); }
  bool metronome() const noexcept { return metronome_.load(std::memory_order_relaxed); }

  // Fader, pan e nível de envio sem recompilar (seção 3, item 5).
  void setParam(std::uint64_t track, ParamKind kind, float value, std::uint64_t send = 0);

  // Teclado do computador para os instrumentos da trilha marcada no grafo.
  void noteOn(int note, float velocity);
  void noteOff(int note);
  void allNotesOff();

  // --- Telemetria -----------------------------------------------------------
  std::int64_t position() const noexcept { return position_.load(std::memory_order_relaxed); }
  bool playing() const noexcept { return playing_.load(std::memory_order_relaxed); }
  // Tocando mas esperando a pré-carga do disco.
  bool waiting() const noexcept { return waiting_.load(std::memory_order_relaxed); }
  std::uint64_t diskUnderruns() const noexcept { return diskUnderruns_.load(); }
  std::uint64_t nonFiniteBlocks() const noexcept { return nonFinite_.load(); }
  int workerThreads() const noexcept { return workers_.threads(); }
  bool audioRunning() const noexcept { return running_.load(); }

  // Carga do callback (tempo de processamento / duração do bloco), em
  // passos de 0,5%: percentis desde o último reset.
  struct LoadStats {
    float p50 = 0.0f;
    float p99 = 0.0f;
    float max = 0.0f;
    std::uint64_t blocks = 0;
  };
  LoadStats loadStats() const;
  void resetLoadStats();

  // --- Render offline -------------------------------------------------------
  // Na thread que chama, com o áudio parado: processa `frames` quadros como o
  // callback faria, esperando o disco quando os dados ainda não chegaram.
  void renderOffline(float* const* outputs, std::uint32_t channels, std::uint32_t frames);

  // --- IAudioCallback ---------------------------------------------------------
  void audioStarting(const platform::AudioStreamFormat& format) override;
  void process(float* const* outputs, std::uint32_t channels,
               std::uint32_t frames) noexcept override;
  void audioStopped() override;

  // Processa um nó (worker ou thread de áudio).
  void processNode(Node& node) noexcept;

 private:
  using Command = detail::EngineCommand;
  using Note = detail::EngineNote;

  bool uiOwnsCommands() const;
  void applyCommands() noexcept;
  void applyParam(const Command& c) noexcept;
  void processBlock(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept;
  void runGraph(CompiledGraph& g, std::uint32_t frames) noexcept;
  void readClips(Node& node) noexcept;
  void runInserts(Node& node) noexcept;
  void mixInputs(Node& node) noexcept;
  void applyFader(Node& node) noexcept;
  void collectKeyboard(CompiledGraph& g) noexcept;
  void emitAutomation(Node& node) noexcept;
  void fillTransport(const CompiledGraph& g) noexcept;
  void renderMetronome(float* const* outputs, std::uint32_t channels,
                       std::uint32_t frames) noexcept;
  void recordLoad(double seconds, std::uint32_t frames) noexcept;
  void waitForDisk(CompiledGraph& g, std::uint32_t frames);

  double sampleRate_ = 48000.0;
  std::uint32_t maxBlock_ = 512;
  WorkerPool workers_;
  EngineClock clock_;

  SpscQueue<Command, 256> commands_;
  SpscQueue<CompiledGraph*, 16> retired_;
  SpscQueue<Note, 256> notes_;

  // Estado da thread de áudio.
  std::atomic<CompiledGraph*> current_{nullptr};
  bool rolling_ = false;  // tocando e o disco pronto
  bool wantPlay_ = false;
  std::uint32_t epoch_ = 0;
  PlaybackMap map_;
  std::int64_t k_ = 0;
  // Bloco em curso (lidos por processNode nos workers).
  std::int64_t blockPos_ = 0;
  std::uint32_t blockFrames_ = 0;
  plugins::TransportInfo transport_;
  // Metrônomo.
  int clickRemaining_ = 0;
  double clickPhase_ = 0.0;
  double clickFreq_ = 0.0;

  std::atomic<std::int64_t> position_{0};
  std::atomic<bool> playing_{false};
  std::atomic<bool> waiting_{false};
  std::atomic<bool> metronome_{false};
  std::atomic<std::uint64_t> appliedGeneration_{0};
  std::atomic<std::uint64_t> diskUnderruns_{0};
  std::atomic<std::uint64_t> nonFinite_{0};
  std::atomic<bool> running_{false};

  // Histograma da carga: 0..200% em passos de 0,5%.
  static constexpr int kLoadBuckets = 401;
  std::array<std::atomic<std::uint32_t>, kLoadBuckets> loadHist_{};
  std::atomic<float> loadMax_{0.0f};

  bool streaming_ = false;
  std::atomic<bool> audioFinished_{true};
  std::uint64_t requestedGeneration_ = 0;
  bool offline_ = false;
};

}  // namespace naar::audio
