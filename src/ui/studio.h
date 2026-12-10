#pragma once

// Etapa 1 na thread da interface: dispositivo de áudio, varredura, navegador
// de plugins, trilha de teste com teclado do computador e editor em janela
// própria. Desenha com ImGui; tudo aqui roda na thread da interface.

#include <windows.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "audio/test_track_engine.h"
#include "platform/audio_device.h"
#include "plugins/plugin_instance.h"
#include "scanner/scanner.h"
#include "ui/plugin_editor_window.h"
#include "ui/settings.h"

namespace naar::ui {

// --measure-audio: toca a trilha de teste por N segundos e grava os números.
struct AudioMeasureOptions {
  int seconds = 0;  // 0 = sem medição
  bool overrideMode = false;
  platform::ShareMode mode = platform::ShareMode::Shared;
  std::uint32_t blockSize = 0;
  std::uint32_t sampleRate = 0;
  std::wstring pluginPath;  // VST3 carregado na trilha durante a medição
  // Por padrão a medição roda muda (volume 0, a cadeia inteira processa).
  bool audible = false;
  std::filesystem::path out;
};

// Números do áudio para o painel de desempenho.
struct AudioPerf {
  bool running = false;
  std::string device;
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
};

class Studio final : public plugins::IPluginListener {
 public:
  // wake: pede um quadro; pode ser chamado de qualquer thread.
  Studio(HWND window, std::filesystem::path dataDir, std::function<void()> wake);
  ~Studio() override;
  Studio(const Studio&) = delete;
  Studio& operator=(const Studio&) = delete;

  // Lê configurações e o cache de plugins; confere plugins novos em segundo
  // plano. Não abre o áudio (só quando a trilha precisa), salvo em medição.
  void start(const AudioMeasureOptions& measure);
  void shutdown();

  // Dentro de um quadro do ImGui.
  void draw();
  // Pelo temporizador da janela. Devolve true se algo visível mudou.
  bool idle();
  bool wantsTimer() const;
  bool quitRequested() const { return quit_; }
  AudioPerf audioPerf() const;

  // IPluginListener (thread da interface, de dentro de plugin->idle()).
  void latencyChanged() override { needReprepare_ = true; }
  void parametersChanged() override {}
  void busesChanged() override { needReprepare_ = true; }
  void restartRequested() override { needReload_ = true; }
  void editorResizeRequested(plugins::EditorSize size) override { editor_.resizeToEditor(size); }

 private:
  static void deviceNotify(void* context);

  // Áudio.
  bool openAudio();
  void stopAudio();
  void ensureAudio();
  bool pollDevice();
  // Plugin da trilha.
  void loadPlugin(const plugins::PluginDescription& description);
  void removePlugin();
  bool preparePlugin(plugins::IPluginInstance& plugin);
  void reprepare();
  void reloadWithState();
  void saveState();
  void restoreState();
  std::filesystem::path statePath() const;
  void openEditor();
  // Varredura.
  void rebuildLists();
  // Desenho.
  void drawMenu();
  void drawBrowser();
  void drawTrack();
  void drawAudio();
  void handleKeyboard();
  // Medição.
  void measureStep();
  // completed: false se a janela fechou antes do tempo.
  void finishMeasurement(bool completed);
  void ensureOle();

  HWND window_;
  std::filesystem::path dataDir_;
  std::function<void()> wake_;
  Settings settings_;
  Settings edited_;  // valores do painel de áudio antes de "Aplicar"

  std::unique_ptr<platform::IAudioDevice> device_;
  bool audioWanted_ = false;
  std::string deviceError_;
  std::vector<platform::AudioDeviceInfo> devices_;
  audio::TestTrackEngine engine_;
  audio::TestTrackEngine::Meter meter_;

  std::unique_ptr<scanner::Scanner> scanner_;
  std::uint64_t listVersion_ = ~0ull;
  std::vector<plugins::PluginDescription> plugins_;
  std::vector<scanner::ModuleEntry> problems_;  // bloqueados e falhos
  std::vector<std::size_t> filtered_;
  std::array<char, 128> search_{};
  std::string lastSearch_;

  std::unique_ptr<plugins::IPluginInstance> plugin_;
  PluginEditorWindow editor_;
  std::string pluginMessage_;
  bool needReprepare_ = false;
  bool needReload_ = false;

  int octave_ = 4;
  int velocity_ = 100;
  std::array<int, 128> heldByKey_{};  // nota tocada por cada tecla (-1 = solta)

  bool showBrowser_ = true;
  bool showTrack_ = true;
  bool showAudio_ = true;

  AudioMeasureOptions measure_;
  bool measuring_ = false;
  std::chrono::steady_clock::time_point measureEnd_;
  std::chrono::steady_clock::time_point nextStep_;
  int measureStep_ = 0;
  int measureNote_ = -1;
  bool quit_ = false;
  bool oleInitialized_ = false;
};

}  // namespace naar::ui
