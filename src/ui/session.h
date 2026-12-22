#pragma once

// O projeto aberto na thread da interface: modelo, desfazer, instâncias dos
// plugins de cada slot, grafo de áudio, transporte, salvamento automático e
// picos. Não desenha nada (os painéis em ui/ desenham a partir daqui).

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "audio/disk_streamer.h"
#include "audio/engine.h"
#include "audio/recorder.h"
#include "model/project.h"
#include "model/undo.h"
#include "ofx/host.h"
#include "plugins/plugin_instance.h"
#include "render/exporter.h"
#include "ui/peaks.h"
#include "ui/plugin_editor_window.h"
#include "ui/project_io.h"
#include "video/proxy.h"
#include "video/thumbnails.h"
#include "video/video_player.h"

namespace naar::platform {
class GraphicsDevice;
}

namespace naar::ui {

class Session {
 public:
  // wake: pede um quadro (qualquer thread). ensureAudio: liga o dispositivo
  // (thread da interface); devolve false se não houver áudio. beforePlugins:
  // chamado antes de carregar o primeiro plugin (OLE).
  Session(std::filesystem::path dataDir, HWND owner, std::function<void()> wake,
          std::function<bool()> ensureAudio, std::function<void()> beforePlugins);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // --- Projeto ----------------------------------------------------------------
  model::Project& project() { return project_; }
  const model::Project& project() const { return project_; }
  const model::UndoStack& history() const { return undo_; }
  const std::filesystem::path& file() const { return file_; }
  bool dirty() const { return forcedDirty_ || undo_.dirty(); }
  std::string displayName() const;

  void newProject();
  bool open(const std::filesystem::path& file, std::string* error);
  bool recover(const SessionRecord& record, std::string* error);
  bool save(std::string* error);
  bool saveAs(const std::filesystem::path& file, std::string* error);
  // Estados atuais dos plugins para dentro do modelo (antes de serializar).
  void captureStates();

  // Uma edição: fn recebe a transação; nada muda se fn não mexer em nada.
  template <typename Fn>
  bool edit(const char* name, Fn&& fn) {
    model::Transaction tx(project_, name);
    fn(tx);
    return commit(tx.finish());
  }
  bool commit(std::unique_ptr<model::Command> command);
  bool undo();
  bool redo();

  // Mídia offline (arquivo sumiu ou mudou de lugar).
  bool mediaOnline(model::Id media) const;
  std::vector<model::Id> offlineMedia() const;
  bool relinkMedia(model::Id media, const std::filesystem::path& file, std::string* error);
  // Lê o arquivo e acrescenta a mídia (ou devolve a que já existe).
  model::Id importMedia(model::Transaction& tx, const std::filesystem::path& file,
                        std::string* error);

  // --- Áudio --------------------------------------------------------------------
  audio::Engine& engine() { return engine_; }
  // Com o dispositivo parado: novo formato.
  // workers < 0: o padrão do WorkerPool.
  // Menor bloco para o qual o motor e os plugins são preparados (D-056).
  static constexpr std::uint32_t kPrepareBlock = 1024;
  void prepareAudio(double sampleRate, std::uint32_t maxBlock, int workers = -1);
  bool audioPrepared() const { return prepared_; }
  double sampleRate() const { return engine_.sampleRate(); }

  // --- Transporte ---------------------------------------------------------------
  void play();
  void stop();
  void togglePlay();
  bool playing() const { return playing_; }
  bool waitingForDisk() const { return playing_ && engine_.waiting(); }
  // Cursor (parado) ou posição tocando.
  Flicks position() const;
  void locate(Flicks time);
  struct Loop {
    bool enabled = false;
    Flicks start = 0;
    Flicks end = 0;
  };
  const Loop& loop() const { return loop_; }
  void setLoop(Loop loop);
  void setMetronome(bool on) { engine_.setMetronome(on); }
  bool metronome() const { return engine_.metronome(); }

  // --- Gravação (etapa 5) -------------------------------------------------------
  // Grava nas trilhas armadas com entrada de áudio, a partir do cursor, sem
  // loop (D-070). Parar (stop) termina a gravação e põe os clips gravados nas
  // trilhas num só passo de desfazer ("Gravar").
  bool record(std::string* error);
  bool recording() const { return recorder_.active(); }
  // Canais da entrada do dispositivo aberto (0 sem entrada), para a interface.
  void setInputChannels(int channels) { inputChannels_ = channels; }
  int inputChannels() const { return inputChannels_; }
  audio::Recorder::Stats recordStats() const { return recorder_.stats(); }
  // Clips da última gravação (vazio se nada foi gravado).
  const std::vector<model::Id>& lastRecorded() const { return lastRecorded_; }
  // Onde ficam os arquivos gravados: <Projeto>_dados/gravacoes, ou a pasta
  // de dados do programa para projetos sem nome.
  std::filesystem::path recordingsFolder() const;
  // Latência que o relógio da entrada não vê, em amostras (por dispositivo).
  void setInputCalibration(std::int64_t samples) { engine_.setInputCalibration(samples); }
  // Calibração por loopback: toca um impulso e mede onde ele volta.
  enum class Calibration : std::uint8_t { Idle, Running, Done, Failed };
  void startCalibration();
  Calibration calibrationState() const { return calibrationState_; }
  // Done: a calibração medida (já aplicada ao motor).
  std::int64_t calibrationValue() const { return calibrationValue_; }

  // --- Automação (etapa 5) ---------------------------------------------------
  // Faixas em Write, Touch ou Latch gravam enquanto o transporte anda (D-071).
  // A interface chama automationTouch a cada quadro em que o controle está
  // pego, com o valor normalizado (0..1); sem toque por um instante, ele é
  // solto. Parâmetros de plugin são vistos sozinhos (lastEdit do plugin).
  // Parar grava tudo num passo de desfazer ("Gravar automação").
  void automationTouch(model::Id track, const model::AutomationTarget& target, double value);
  void automationRelease(model::Id track, const model::AutomationTarget& target);
  // O alvo está sendo escrito: o controle não muda o valor fixo da trilha.
  bool automationWriting(model::Id track, const model::AutomationTarget& target) const;
  // Volta à curva antiga depois do trecho gravado.
  static constexpr Flicks kAutomationGlide = kFlicksPerSecond / 10;

  // Trilha que recebe o teclado do computador (instrumentos).
  model::Id keyboardTrack() const { return keyboardTrack_; }
  void setKeyboardTrack(model::Id track);

  // Medidores de pico por trilha (o master pelo id de project().master).
  struct Meter {
    float left = 0.0f;  // pico com queda de 20 dB/s
    float right = 0.0f;
    bool clipped = false;  // passou de 0 dBFS (zera com resetClip)
  };
  // Lê e zera os picos do grafo em uso. Uma vez por quadro.
  void updateMeters();
  Meter meter(model::Id track) const;
  void resetClip(model::Id track);

  // --- Plugins ------------------------------------------------------------------
  plugins::IPluginInstance* instance(model::Id slot);
  // Mensagem de erro do slot (plugin não encontrado, recusou o formato...).
  std::string slotError(model::Id slot) const;
  // Carrega e prepara o plugin; só então acrescenta o slot (desfazível).
  model::Id insertPlugin(model::Id track, std::size_t index,
                         const plugins::PluginDescription& description, std::string* error);
  void removePlugin(model::Id track, model::Id slot);
  void openEditor(model::Id slot);
  void closeEditor(model::Id slot);
  bool editorOpen(model::Id slot) const;

  // --- Isolamento (seção 6) -------------------------------------------------------
  // plughost: naar-plughost.exe; o naar-plughost32.exe dos plugins de 32 bits
  // fica ao lado dele. forced(caminho do módulo): o módulo tem de
  // rodar isolado (lista de bloqueio). Chamar antes de abrir um projeto.
  void setIsolation(std::filesystem::path plughost,
                    std::function<bool(const std::string& modulePath)> forced);
  bool slotCrashed(model::Id slot) const;
  bool slotSandboxed(model::Id slot) const;
  // Plugin de 32 bits (etapa 9): sempre isolado, no naar-plughost32.exe.
  bool slot32Bit(model::Id slot) const;
  // Liga ou desliga o isolamento do slot (desfazível) e recarrega o plugin
  // com o estado de agora. Módulo da lista de bloqueio continua isolado.
  void setSandboxed(model::Id track, model::Id slot, bool sandboxed);
  // Plugin caído: abre de novo com o último estado salvo no projeto.
  void reloadPlugin(model::Id slot);

  // --- Picos --------------------------------------------------------------------
  // Picos do n-ésimo fluxo de áudio da mídia; nullptr enquanto calcula.
  std::shared_ptr<const Peaks> peaks(model::Id media, int stream);

  // --- Laço ---------------------------------------------------------------------
  // Pelo temporizador da janela: idle dos plugins, grafos devolvidos,
  // reconstrução do grafo, salvamento automático. true se algo visível mudou.
  bool tick();
  // 0: nada vivo; senão, intervalo pedido para tick() em ms.
  unsigned timerIntervalMs() const;
  void setAutosaveInterval(std::chrono::seconds interval) { autosaveInterval_ = interval; }
  // Força o salvamento automático agora (testes).
  void autosaveNow();
  // Fechar: para o áudio do projeto, fecha editores, apaga o salvamento
  // automático e o registro da sessão.
  void shutdown();

  std::uint64_t graphRebuilds() const { return graphRebuilds_; }

  // --- Vídeo (etapa 6) ----------------------------------------------------------
  // Dispositivo da interface para decodificar e mostrar (nullptr: solta).
  void setGraphics(platform::GraphicsDevice* device, bool hardwareDecode = true);
  platform::GraphicsDevice* graphics() const { return graphics_; }
  video::VideoPlayer& video() { return video_; }
  // Algum clip de vídeo no projeto.
  bool hasVideo() const { return videoClips_ > 0; }
  // Instante que está saindo nos alto-falantes no instante `steadyNs`
  // (midiClockNow): a amostra publicada pelo motor menos a latência de saída
  // mais o tempo decorrido desde o callback (seção 9). Parado: o cursor.
  Flicks audibleTime(std::int64_t steadyNs) const;
  // Miniatura do clip de vídeo no instante `sourceTime` da mídia (seção 10).
  video::ThumbnailCache::Image thumbnail(const model::Clip& clip, Flicks sourceTime);
  // Scrub de áudio (configuração, desligado por padrão): parado, cada
  // chamada durante o arrasto do cursor toca um trecho de kScrubMs a partir de
  // `time`; segurando o mouse no lugar, o trecho se repete.
  static constexpr int kScrubMs = 70;
  void setAudioScrub(bool enabled) { audioScrub_ = enabled; }
  bool audioScrub() const { return audioScrub_; }
  void scrub(Flicks time);
  bool scrubbing() const { return scrubbing_; }
  // Host OFX do preview e da exportação (etapa 8, seção 8).
  ofx::Host& ofxHost() { return ofxHost_; }

  // --- Proxies (etapa 8, seção 7) ------------------------------------------------
  // Botão global: o preview lê os proxies prontos; a exportação, o original.
  void setUseProxies(bool use);
  bool useProxies() const { return useProxies_; }
  // Pede o proxy da mídia (fila de fundo). false: sem vídeo ou já tem.
  bool requestProxy(model::Id media);
  // Pede os proxies que a seção 7 quer (> 1080p, HEVC/AV1 de GOP longo).
  // Chamado ao importar; desligável (testes).
  void setAutoProxies(bool enabled) { autoProxies_ = enabled; }
  // Estado da geração (nullopt: nada pedido para a mídia).
  std::optional<video::ProxyMaker::Status> proxyStatus(model::Id media) const;
  bool proxiesBusy() const { return proxyMaker_ != nullptr && proxyMaker_->busy(); }
  // Pasta dos proxies: <Projeto>_dados/proxies (sem título: na pasta de dados).
  std::filesystem::path proxyFolder() const;

  // Tocando e andando (não esperando o disco): conta quadros perdidos.
  bool videoRolling() const { return playing_ && prepared_ && engine_.audioClock().rolling; }

  // --- Exportação (etapa 7) -----------------------------------------------------
  // Começa a exportar (seção 11): para o transporte, tira os plugins do motor
  // ao vivo, prepara-os para render offline e entrega uma cópia do projeto à
  // thread da exportação. Enquanto exporting(), a edição fica bloqueada
  // (commit recusa) e o grafo ao vivo não muda.
  bool startExport(const render::ExportSettings& settings, std::string* error);
  bool exporting() const { return exporter_ != nullptr; }
  render::Exporter::Progress exportProgress() const;
  void cancelExport();
  // Depois que a thread acaba (tick), devolve os plugins ao tempo real e o
  // resultado; nada enquanto exporta.
  std::optional<render::Exporter::Result> takeExportResult();
  // Threads do motor da exportação (< 0: o padrão).
  void setExportWorkers(int workers) { exportWorkers_ = workers; }

 private:
  struct LiveSlot;
  class SlotListener;
  struct Buried {
    std::unique_ptr<LiveSlot> slot;
    std::uint64_t generation = 0;
  };

  void resetProject(model::Project project, std::filesystem::path file);
  void syncPlugins();
  void createInstance(LiveSlot& live, const model::PluginSlot& slot);
  std::unique_ptr<plugins::IPluginInstance> makeInstance(const plugins::PluginDescription& d,
                                                         bool sandboxed, bool x86,
                                                         std::string* error);
  bool mustIsolate(const std::string& modulePath) const;
  bool usable(const LiveSlot& live) const;
  void rebuildGraph();
  void rebuildVideo();
  void finishExport();
  void collectProxies();
  void dropMissingProxies();
  void autoProxy(model::Id media);
  void collectGarbage();
  void processPending();
  void maybeAutosave();
  void writeAutosave();
  std::filesystem::path autosaveFile() const;
  void relocate();
  void checkMedia();
  // Gravação: espera o motor soltar a sessão e põe os clips.
  bool finishRecording(bool wait);
  void checkCalibration();
  // Clips MIDI das notas gravadas (dentro da transação "Gravar").
  void addRecordedMidi(model::Transaction& tx, std::vector<model::Id>& clips);
  // Automação: começa no play, anda no tick, grava no stop.
  struct AutoWriter;
  void startAutomation();
  void stepAutomation();
  void finishAutomation();
  double staticValue(const AutoWriter& w);
  void touchWriter(AutoWriter& w, double value, Flicks at);
  void releaseWriter(AutoWriter& w, Flicks at);

  std::filesystem::path dataDir_;
  HWND owner_;
  std::function<void()> wake_;
  std::function<bool()> ensureAudio_;
  std::function<void()> beforePlugins_;
  std::filesystem::path plughost_;
  std::function<bool(const std::string&)> forcedIsolation_;

  model::Project project_;
  model::UndoStack undo_;
  std::filesystem::path file_;
  bool forcedDirty_ = false;
  std::map<model::Id, bool> mediaOnline_;

  audio::Engine engine_;
  audio::DiskStreamer disk_;
  bool prepared_ = false;
  std::uint64_t builtRevision_ = ~0ull;
  bool graphDirty_ = true;
  std::uint64_t graphRebuilds_ = 0;

  std::map<model::Id, std::unique_ptr<LiveSlot>> slots_;
  std::vector<Buried> buried_;

  // Antes do player: as cadeias do player usam o host até o fim.
  ofx::Host ofxHost_;
  video::VideoPlayer video_;
  std::size_t videoClips_ = 0;
  bool useProxies_ = false;
  bool autoProxies_ = true;
  std::unique_ptr<video::ProxyMaker> proxyMaker_;
  // Proxies prontos desta sessão (voltam ao modelo depois de desfazer).
  std::map<model::Id, std::string> proxyReady_;
  std::vector<model::Id> autoProxyPending_;
  platform::GraphicsDevice* graphics_ = nullptr;
  bool hardwareDecode_ = true;
  std::unique_ptr<render::Exporter> exporter_;
  std::optional<render::Exporter::Result> exportResult_;
  int exportWorkers_ = -1;
  bool audioScrub_ = false;
  bool scrubbing_ = false;
  std::chrono::steady_clock::time_point scrubEnd_{};
  std::unique_ptr<video::ThumbnailCache> thumbs_;

  bool playing_ = false;
  std::uint32_t epoch_ = 0;
  bool located_ = false;
  Flicks cursor_ = 0;
  Loop loop_;
  model::Id keyboardTrack_ = model::kNoId;
  audio::Recorder recorder_;
  bool recordStopping_ = false;        // pediu ao motor para soltar a sessão
  std::vector<model::Id> midiTracks_;  // armadas com entrada MIDI
  std::vector<audio::RecordedMidi> midiEvents_;
  Flicks recordFrom_ = 0;
  struct AutoWriter {
    model::Id track = model::kNoId;
    model::AutomationTarget target;
    model::AutomationMode mode = model::AutomationMode::Read;
    bool touched = false;
    bool writing = false;
    std::chrono::steady_clock::time_point touchedAt;
    std::uint64_t lastEdit = 0;  // plugin: último lastEdit() visto
    double value = 0.0;          // valor tocado (ou o último)
    bool hasValue = false;
    Flicks from = 0;      // começo do trecho em curso
    Flicks lastStep = 0;  // posição do tick anterior
    std::vector<model::AutomationPoint> points;
    struct Segment {
      Flicks from = 0;
      Flicks to = 0;
      std::vector<model::AutomationPoint> points;
    };
    std::vector<Segment> segments;
  };
  std::vector<AutoWriter> writers_;
  int inputChannels_ = 0;
  std::vector<model::Id> lastRecorded_;
  std::unique_ptr<audio::CalibrationRun> calibrationRun_;
  Calibration calibrationState_ = Calibration::Idle;
  std::int64_t calibrationValue_ = 0;
  std::map<model::Id, Meter> meters_;
  std::chrono::steady_clock::time_point metersAt_;

  std::chrono::seconds autosaveInterval_{120};
  std::chrono::steady_clock::time_point nextAutosave_;
  std::uint64_t autosavedRevision_ = 0;
  bool autosaveNeeded_ = false;
  AutosaveWriter autosaveWriter_;
  std::filesystem::path untitledAutosave_;
  std::optional<SessionRecord> recoveredFrom_;

  std::unique_ptr<PeakCache> peaks_;
};

}  // namespace naar::ui
