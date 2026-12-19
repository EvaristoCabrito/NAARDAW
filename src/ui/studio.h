#pragma once

// A interface da etapa 2 na thread da interface: dispositivo de áudio,
// varredura de plugins, o projeto (Session) e os painéis: transporte,
// navegador, timeline, inspetor e mixer. Desenha com ImGui.

#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "platform/audio_device.h"
#include "platform/midi_input.h"
#include "plugins/plugin_instance.h"
#include "scanner/scanner.h"
#include "ui/browser.h"
#include "ui/audio_controller.h"
#include "ui/editor_state.h"
#include "ui/export_dialog.h"
#include "ui/inspector.h"
#include "ui/mixer.h"
#include "ui/note_editor.h"
#include "ui/project_io.h"
#include "ui/session.h"
#include "ui/settings.h"
#include "ui/shortcuts.h"
#include "ui/timeline.h"
#include "ui/transport_bar.h"
#include "ui/video_preview.h"

namespace naar::ui {

// --measure-audio: toca notas no plugin dado por N segundos e grava os números.
struct AudioMeasureOptions {
  int seconds = 0;  // 0 = sem medição
  bool overrideMode = false;
  platform::ShareMode mode = platform::ShareMode::Shared;
  std::uint32_t blockSize = 0;
  std::uint32_t sampleRate = 0;
  std::wstring pluginPath;  // VST3 carregado na trilha durante a medição
  // Por padrão a medição roda muda (volume da trilha em silêncio; a cadeia
  // inteira processa).
  bool audible = false;
  std::filesystem::path out;
  bool overrideApi = false;
  platform::AudioApi api = platform::AudioApi::Wasapi;
};

struct StudioOptions {
  AudioMeasureOptions measure;
  std::filesystem::path
      openFile;             // projeto da linha de comando (com --measure-audio: toca em laço)
  int autosaveSeconds = 0;  // 0 = padrão da especificação (120 s)
  // Teste do salvamento automático (critério 5 da etapa 2):
  // --test-edits <mídia>: aplica uma sequência fixa de edições com a mídia,
  // força o salvamento automático e grava o projeto em --test-ready; depois
  // continua aberto até o processo ser morto.
  std::filesystem::path testEditsMedia;
  std::filesystem::path testReady;
  // --recover-report <arquivo>: recupera a sessão que caiu, grava o projeto
  // recuperado (JSON) e fecha.
  std::filesystem::path recoverReport;
  // Medição ou teste automático: a janela abre sem tomar o foco e fecha sem
  // perguntar nada (uma tecla digitada nela por engano não trava o fechamento).
  bool automatic = false;
};

// Números do áudio para o painel de desempenho.
struct AudioPerf {
  bool running = false;
  std::string device;
  std::string api;
  std::string mode;
  std::string sampleFormat;
  std::uint32_t sampleRate = 0;
  std::uint32_t periodFrames = 0;
  std::uint32_t bufferFrames = 0;
  double latencyMs = 0.0;
  float loadPercent = 0.0f;
  float maxLoadPercent = 0.0f;
  std::uint64_t callbacks = 0;
  std::uint64_t underruns = 0;
  std::uint64_t overloads = 0;
  std::uint64_t nonFinite = 0;
  int reconnects = 0;
};

class Studio {
 public:
  // wake: pede um quadro; pode ser chamado de qualquer thread.
  Studio(HWND window, std::filesystem::path dataDir, std::function<void()> wake);
  ~Studio();
  Studio(const Studio&) = delete;
  Studio& operator=(const Studio&) = delete;

  // Lê configurações, atalhos e o cache de plugins; confere plugins novos em
  // segundo plano; abre o projeto pedido ou oferece recuperar uma sessão que
  // caiu. Não abre o áudio (só ao tocar), salvo em medição.
  void start(const StudioOptions& options);
  void shutdown();

  // Dentro de um quadro do ImGui. dockspace: id do DockSpace da janela.
  void draw(unsigned dockspace);
  // Fora de um quadro: o que abre caixas de diálogo do Windows.
  bool hasDeferred() const { return !deferred_.empty(); }
  void runDeferred();
  // Pelo temporizador da janela. Devolve true se algo visível mudou.
  bool idle();
  // 0 = nada vivo (sem temporizador); senão, o intervalo em ms.
  unsigned timerIntervalMs() const;
  bool quitRequested() const { return quit_; }
  AudioPerf audioPerf() const;
  // Título da janela ("Projeto* — NAAR").
  std::wstring windowTitle() const;

  // WM_DEVICECHANGE: um dispositivo (MIDI, USB) entrou ou saiu.
  void devicesChanged();

  // Dispositivo D3D11 da janela (pronto, perdido: nullptr, recriado).
  void setGraphics(platform::GraphicsDevice* device);
  // Vídeo tocando: a janela desenha a cada vsync (seção 10).
  bool wantsEveryFrame() const;

  // Arquivos soltos do Explorer; point em coordenadas da área cliente.
  void dropFiles(const std::vector<std::filesystem::path>& files, POINT point);
  // Antes de fechar: pergunta sobre alterações não salvas. false = cancelar.
  bool confirmClose();

 private:
  static void deviceNotify(void* context);
  static void watcherNotify(void* context);
  static void midiReceived(void* context, std::int64_t timeNs, std::uint32_t message) noexcept;

  // Áudio.
  bool openAudio();
  void stopAudio();
  bool ensureAudio();
  bool pollDevice();
  void ensureOle();
  platform::IAudioDevice* device() const { return audio_ != nullptr ? audio_->device() : nullptr; }
  bool audioRunning() const;
  // Entradas MIDI: abre as ligadas que existirem (com o áudio ligado).
  void openMidi();
  void drawMidi();
  // Entrada de áudio: aplica a calibração salva para a configuração aberta e
  // salva a que acabou de ser medida.
  void syncCalibration();
  void drawInput();
  // Projeto.
  bool confirmDiscard();
  void newProject();
  void openProject();
  void openProjectFile(const std::filesystem::path& file);
  bool save();
  bool saveAs();
  void importDialog();
  void relinkDialog(model::Id media);
  void insertPlugin(const plugins::PluginDescription& d, model::Id track);
  void afterLoad();
  void defer(std::function<void()> fn) { deferred_.push_back(std::move(fn)); }
  // Desenho.
  void setupLayout(unsigned dockspace);
  void drawMenu();
  void drawAudio();
  void drawModals();
  void handleShortcuts();
  void handleKeyboard();
  void releaseNotes();
  // Medição e testes.
  void startMeasurement();
  void measureStep();
  void finishMeasurement(bool completed);
  void testEditsStep();
  void writeRecoverReport();

  HWND window_;
  std::filesystem::path dataDir_;
  std::function<void()> wake_;
  Settings settings_;
  Settings edited_;  // valores do painel de áudio antes de "Aplicar"
  Shortcuts shortcuts_;
  StudioOptions options_;

  std::unique_ptr<AudioController> audio_;
  std::unique_ptr<platform::DeviceWatcher> watcher_;
  std::atomic<bool> devicesChanged_{false};
  bool audioWanted_ = false;
  std::vector<platform::AudioDeviceInfo> devices_;
  std::vector<platform::AudioDeviceInfo> inputDevices_;  // lida ao abrir a caixa
  std::string appliedCalibration_;                       // chave da calibração aplicada ao motor
  bool calibrating_ = false;
  platform::MidiInputs midi_;
  std::vector<platform::MidiInputInfo> midiList_;  // lida ao abrir e a cada WM_DEVICECHANGE
  std::vector<std::string> midiErrors_;

  std::unique_ptr<scanner::Scanner> scanner_;
  std::unique_ptr<Session> session_;
  EditorState editor_;
  BrowserView browser_;
  TimelineView timeline_;
  MixerView mixer_;
  NoteEditorView notes_;
  InspectorView inspector_;
  TransportBar transport_;
  VideoPreview preview_;
  ExportDialog exportDialog_;
  std::vector<std::function<void()>> deferred_;
  bool runningDeferred_ = false;

  // Janelas e caixas.
  bool showBrowser_ = true;
  bool showTimeline_ = true;
  bool showInspector_ = true;
  bool showMixer_ = true;
  bool showNotes_ = false;
  bool showAudio_ = false;
  bool showVideo_ = true;
  bool layoutDone_ = false;
  std::vector<SessionRecord> crashed_;
  bool askRecover_ = false;
  bool askOffline_ = false;
  bool askAbout_ = false;
  std::string message_;  // caixa de aviso

  // Teclado musical.
  bool musicalKeyboard_ = false;
  int octave_ = 4;
  int velocity_ = 100;
  std::array<int, 128> heldByKey_{};  // nota tocada por cada tecla (-1 = solta)

  // Medição e testes.
  bool measuring_ = false;
  model::Id measureSlot_ = model::kNoId;
  std::string measureProject_;  // projeto tocando em laço na medição (vazio = nenhum)
  std::chrono::steady_clock::time_point measureEnd_;
  std::chrono::steady_clock::time_point nextStep_;
  int measureStep_ = 0;
  int measureNote_ = -1;
  int testStep_ = -1;
  bool quit_ = false;
  bool oleInitialized_ = false;
};

}  // namespace naar::ui
