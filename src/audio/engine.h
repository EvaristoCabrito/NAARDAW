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
#include "audio/record_session.h"
#include "audio/worker_pool.h"
#include "core/mpsc_queue.h"
#include "core/spsc_queue.h"
#include "platform/audio_device.h"

namespace naar::audio {

enum class ParamKind : std::uint8_t { Volume, Pan, SendLevel };

// Mensagem MIDI de um dispositivo externo, com o instante em que chegou.
struct MidiInput {
  std::int64_t time = 0;  // std::chrono::steady_clock, em nanossegundos
  std::uint8_t status = 0;
  std::uint8_t data1 = 0;
  std::uint8_t data2 = 0;
};

// Instante atual no relógio de MidiInput::time.
std::int64_t midiClockNow() noexcept;

namespace detail {
struct EngineCommand {
  enum class Type : std::uint8_t {
    None,
    Graph,
    Play,
    Stop,
    Locate,
    Param,
    Record,
    StopRecord,
    Calibrate,
    HoldLane
  };
  Type type = Type::None;
  CompiledGraph* graph = nullptr;
  RecordSession* record = nullptr;
  CalibrationRun* calibration = nullptr;
  std::uint32_t epoch = 0;
  std::int64_t origin = 0;
  LoopRange loop;
  std::uint64_t track = 0;
  std::uint64_t send = 0;
  ParamKind param = ParamKind::Volume;
  float value = 0.0f;
  // HoldLane: o alvo da faixa (track, kind, send = slot, paramId) e se segura.
  model::AutomationTargetKind laneKind = model::AutomationTargetKind::Volume;
  std::uint32_t paramId = 0;
  bool hold = false;
};
struct EngineNote {
  bool on = false;
  bool allOff = false;
  std::uint8_t note = 0;
  float velocity = 0.0f;
};
}  // namespace detail

// Render offline (exportação): vê cada bloco do grafo depois de processado,
// com a saída pós-fader de todos os nós (stems).
class OfflineTap {
 public:
  virtual ~OfflineTap() = default;
  virtual void block(const CompiledGraph& graph, std::uint32_t frames) noexcept = 0;
};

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
  // Gravação de automação: a faixa segurada não toca (o controle ao vivo vale).
  void holdLane(std::uint64_t track, const model::AutomationTarget& target, bool hold);
  // Latência da saída do dispositivo (amostras): a gravação MIDI põe a nota
  // onde o músico ouvia a timeline ao tocar.
  std::int64_t outputLatency() const noexcept {
    return outputLatency_.load(std::memory_order_relaxed);
  }
  void setOutputLatency(std::int64_t samples) noexcept {
    outputLatency_.store(samples, std::memory_order_relaxed);
  }
  bool metronome() const noexcept { return metronome_.load(std::memory_order_relaxed); }

  // Fader, pan e nível de envio sem recompilar (seção 3, item 5).
  void setParam(std::uint64_t track, ParamKind kind, float value, std::uint64_t send = 0);

  // Teclado do computador para os instrumentos da trilha marcada no grafo.
  void noteOn(int note, float velocity);
  void noteOff(int note);
  void allNotesOff();

  // MIDI externo (qualquer thread, sem alocar nem travar). Toca o
  // instrumento da trilha marcada com latência de exatamente um callback: a
  // mensagem que chegou d antes do início do callback entra a (bloco - d)
  // amostras dele (D-051). CCs mapeados (model::MidiControl) viram mudança de
  // parâmetro no mesmo ponto e não chegam ao plugin como MIDI.
  bool pushMidi(const MidiInput& message) noexcept { return midiIn_.tryPush(message); }
  // Último controlador recebido, para "aprender": 0 = nenhum; senão
  // (contagem << 16) | (canal << 8) | número do CC.
  std::uint32_t lastController() const noexcept {
    return lastController_.load(std::memory_order_relaxed);
  }

  // --- Entrada e gravação (etapa 5) -------------------------------------------
  // Grava a entrada nas filas da sessão enquanto o transporte toca. A
  // primeira amostra gravada recebe a posição da timeline que estava tocando
  // quando ela foi ouvida: bloco − PDC − ida e volta − calibração. Se a ida e
  // volta ou o PDC mudam no meio, o motor tira ou põe amostras para a
  // posição continuar certa. A sessão volta por takeFinishedRecording().
  void startRecording(RecordSession* session);
  void stopRecording();
  RecordSession* takeFinishedRecording() noexcept {
    return finishedRecord_.exchange(nullptr, std::memory_order_acq_rel);
  }
  // Latência que o relógio não vê, medida por calibrate() (amostras).
  void setInputCalibration(std::int64_t samples) noexcept {
    inputCalibration_.store(samples, std::memory_order_relaxed);
  }
  std::int64_t inputCalibration() const noexcept {
    return inputCalibration_.load(std::memory_order_relaxed);
  }
  // Última ida e volta informada pelo dispositivo (-1: sem entrada ou formando).
  std::int64_t inputRoundTrip() const noexcept {
    return roundTrip_.load(std::memory_order_relaxed);
  }
  // Toca um impulso e enche run.buffer com a entrada alinhada; run.done
  // quando acaba. A interface não mexe em run antes disso.
  void calibrate(CalibrationRun* run);

  // --- Telemetria -----------------------------------------------------------
  std::int64_t position() const noexcept { return position_.load(std::memory_order_relaxed); }

  // Relógio do vídeo (seção 9): a amostra da timeline que o último callback
  // começou a entregar, o instante em que ele começou (midiClockNow) e se o
  // transporte andava. Publicado de uma vez (seqlock): a leitura nunca mistura
  // dois callbacks.
  struct AudioClock {
    std::int64_t sample = 0;
    std::int64_t time = 0;
    std::uint32_t frames = 0;
    bool rolling = false;
  };
  AudioClock audioClock() const noexcept;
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
  // Só no render offline; nullptr desliga.
  void setOfflineTap(OfflineTap* tap) noexcept { tap_ = tap; }

  // --- IAudioCallback ---------------------------------------------------------
  void audioStarting(const platform::AudioStreamFormat& format) override;
  void process(const platform::AudioInputBlock& input, float* const* outputs,
               std::uint32_t channels, std::uint32_t frames) noexcept override;
  void audioStopped() override;
  // process() com o instante do início do callback (midiClockNow()) dado.
  void processAt(const platform::AudioInputBlock& input, float* const* outputs,
                 std::uint32_t channels, std::uint32_t frames, std::int64_t now) noexcept;

  // Processa um nó (worker ou thread de áudio).
  void processNode(Node& node) noexcept;

 private:
  using Command = detail::EngineCommand;
  using Note = detail::EngineNote;

  bool uiOwnsCommands() const;
  void applyCommands() noexcept;
  void applyParam(const Command& c) noexcept;
  void applyHold(const Command& c) noexcept;
  void recordMidi(const CompiledGraph& g) noexcept;
  // live: eventos ao vivo deste callback (now = seu início); false no render offline.
  void processBlock(const platform::AudioInputBlock& input, float* const* outputs,
                    std::uint32_t channels, std::uint32_t frames, bool live,
                    std::int64_t now) noexcept;
  void monitorInput(Node& node) noexcept;
  void recordBlock(const CompiledGraph* g, std::uint32_t frames) noexcept;
  void calibrationBlock(float* const* outputs, std::uint32_t channels,
                        std::uint32_t frames) noexcept;
  void runGraph(CompiledGraph& g, std::uint32_t frames) noexcept;
  void readClips(Node& node) noexcept;
  // Eventos do bloco para os instrumentos: notas dos clips (soltando o que
  // ficou soando se o tempo pulou, parou ou o grafo mudou) e, na trilha do
  // teclado, os eventos ao vivo. Ordenados por deslocamento.
  void gatherEvents(Node& node) noexcept;
  void runInserts(Node& node) noexcept;
  static const plugins::EventBuffer* withPolyMods(Node& node, const InsertSlot& ins) noexcept;
  void mixInputs(Node& node) noexcept;
  void applyFader(Node& node) noexcept;
  void collectLive(CompiledGraph* g, std::uint32_t frames, std::int64_t now) noexcept;
  void sliceLive(CompiledGraph& g, std::uint32_t from, std::uint32_t len) noexcept;
  // Manda a automação dos parâmetros de plugin; true se mandou algum valor.
  bool emitAutomation(Node& node) noexcept;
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
  MpscQueue<MidiInput, 2048> midiIn_;
  std::atomic<std::uint32_t> lastController_{0};
  std::uint32_t controllerCount_ = 0;  // thread de áudio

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
  // Entrada do bloco em curso (lida por processNode nos workers).
  static constexpr std::uint32_t kMaxInputs = 32;
  const float* inSub_[kMaxInputs] = {};
  std::uint32_t inCount_ = 0;
  std::int64_t inRoundTrip_ = -1;
  std::int64_t streamFrames_ = 0;  // amostras de saída desde o começo (callbacks ao vivo)
  // Gravação e calibração (thread de áudio).
  RecordSession* recording_ = nullptr;
  std::int64_t recordOffset_ = 0;
  std::int64_t pendingPad_ = 0;
  std::int64_t pendingSkip_ = 0;
  CalibrationRun* calibration_ = nullptr;
  std::atomic<RecordSession*> finishedRecord_{nullptr};
  std::atomic<std::int64_t> inputCalibration_{0};
  std::atomic<std::int64_t> roundTrip_{-1};
  std::atomic<std::int64_t> outputLatency_{0};
  std::uint32_t callbackFrames_ = 0;  // amostras do callback atual (MIDI ao vivo)
  // Metrônomo.
  int clickRemaining_ = 0;
  double clickPhase_ = 0.0;
  double clickFreq_ = 0.0;

  std::atomic<std::int64_t> position_{0};
  std::atomic<std::uint32_t> clockSeq_{0};
  std::atomic<std::int64_t> clockSample_{0};
  std::atomic<std::int64_t> clockTime_{0};
  std::atomic<std::uint32_t> clockFrames_{0};
  std::atomic<bool> clockRolling_{false};
  // Só da thread de áudio: o instante publicado, suavizado (D-079).
  double clockSmoothNs_ = 0.0;
  std::uint32_t clockLastFrames_ = 0;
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
  OfflineTap* tap_ = nullptr;
};

}  // namespace naar::audio
