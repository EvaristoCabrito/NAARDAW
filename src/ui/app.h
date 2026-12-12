#pragma once

// Interface do NAAR desenhada com Dear ImGui. Não depende do Windows: a
// plataforma cria a janela, chama ImGui::NewFrame e depois drawFrame().

#include <cstdint>
#include <string>

namespace naar::ui {

// Números mostrados no painel de desempenho (seção 12). Só entram aqui
// medições que já existem; as do áudio e do vídeo chegam nas etapas 1 e 6.
struct PerfStats {
  double frameCpuMsLast = 0.0;
  double frameCpuMsP50 = 0.0;
  double frameCpuMsMax = 0.0;
  std::uint64_t framesDrawn = 0;
  bool cpuValid = false;
  double cpuPercentOfMachine = 0.0;
  double cpuPercentOfOneCore = 0.0;
  std::uint64_t workingSetBytes = 0;
  std::uint64_t privateBytes = 0;
  std::uint64_t vramUsageBytes = 0;
  std::uint64_t vramBudgetBytes = 0;
  std::uint64_t logDropped = 0;
  std::string gpuName;

  // Áudio (etapa 1).
  bool audioRunning = false;
  std::string audioDevice;
  std::string audioMode;
  std::string audioSampleFormat;
  std::uint32_t audioSampleRate = 0;
  std::uint32_t audioPeriodFrames = 0;
  double audioLatencyMs = 0.0;
  float audioLoadPercent = 0.0f;
  float audioMaxLoadPercent = 0.0f;
  std::uint64_t audioCallbacks = 0;
  std::uint64_t audioUnderruns = 0;
  std::uint64_t audioOverloads = 0;
};

class App {
 public:
  // Tema escuro único, escalado para o DPI do monitor (1.0 = 96 dpi).
  void applyStyle(float dpiScale);

  // Área de encaixe e painel de desempenho. Devolve o id do DockSpace.
  unsigned drawFrame(const PerfStats& stats);
  // O item "Painel de desempenho" no menu Exibir (depois dos menus do estúdio).
  void drawMenuBar();

  bool perfPanelVisible() const { return perfPanelVisible_; }

 private:
  void drawPerfPanel(const PerfStats& stats);

  bool perfPanelVisible_ = false;
};

}  // namespace naar::ui
