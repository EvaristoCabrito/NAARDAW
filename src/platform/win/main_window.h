#pragma once

#include <windows.h>

#include <filesystem>

#include "ui/studio.h"

namespace naar::platform {

struct MainWindowOptions {
  // --measure-startup: grava o tempo até o primeiro quadro desenhado e fecha.
  bool measureStartup = false;
  // --measure-idle N: espera a janela assentar, mede N segundos parado e fecha.
  int measureIdleSeconds = 0;
  // --out: arquivo JSON das medições.
  std::filesystem::path measureOut;
  // --measure-audio N e companhia: toca a trilha de teste e grava os números.
  ui::AudioMeasureOptions audio;
};

// Cria a janela principal (Win32 + D3D11 + Dear ImGui) e roda o laço de
// mensagens até a janela fechar. Devolve o código de saída do processo.
int runMainWindow(HINSTANCE instance, const MainWindowOptions& options);

}  // namespace naar::platform
