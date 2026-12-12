#pragma once

// naar.exe --bench projeto.naar --seconds 30 --out resultado.json (seção 12).
// Sem janela: abre o projeto, toca do início num dispositivo nulo no ritmo do
// relógio e grava a carga do callback, falhas do disco e o uso do processo.

#include <cstdint>
#include <filesystem>

namespace naar::ui {

struct BenchOptions {
  std::filesystem::path project;
  int seconds = 30;
  std::filesystem::path out;
  std::uint32_t sampleRate = 48000;
  std::uint32_t blockSize = 128;
  int workers = -1;  // threads do motor; < 0: o padrão
};

// Devolve o código de saída do processo (0 = medido e gravado).
int runBench(const BenchOptions& options, const std::filesystem::path& dataDir);

}  // namespace naar::ui
