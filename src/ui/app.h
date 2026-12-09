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
};

class App {
 public:
  // Tema escuro único, escalado para o DPI do monitor (1.0 = 96 dpi).
  void applyStyle(float dpiScale);

  void drawFrame(const PerfStats& stats);

  bool perfPanelVisible() const { return perfPanelVisible_; }
  bool quitRequested() const { return quitRequested_; }

 private:
  void drawMenuBar();
  void drawPerfPanel(const PerfStats& stats);

  bool perfPanelVisible_ = false;
  bool quitRequested_ = false;
};

}  // namespace naar::ui
