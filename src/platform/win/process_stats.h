#pragma once

#include <cstdint>

namespace naar::platform {

struct ProcessSample {
  std::uint64_t cpuTime100ns = 0;   // núcleo + usuário, todas as threads
  std::uint64_t wallTime100ns = 0;  // relógio do sistema no momento da amostra
  std::uint64_t workingSetBytes = 0;
  std::uint64_t privateBytes = 0;
};

ProcessSample sampleProcess();

// Instante de criação do processo, na mesma base de wallTime100ns.
std::uint64_t processCreationTime100ns();

std::uint64_t systemTimeNow100ns();

// Milissegundos desde a criação do processo (para medir a abertura).
double msSinceProcessStart();

unsigned logicalProcessorCount();

// Uso de CPU entre duas amostras, em % de todos os núcleos (como o Process
// Explorer mostra) e em % de um núcleo.
struct CpuUsage {
  double percentOfMachine = 0.0;
  double percentOfOneCore = 0.0;
};
CpuUsage cpuUsageBetween(const ProcessSample& a, const ProcessSample& b);

// Tempos do sistema inteiro (todos os programas), somados nos núcleos.
struct SystemCpuSample {
  std::uint64_t busy100ns = 0;
  std::uint64_t total100ns = 0;
};
SystemCpuSample sampleSystemCpu();

// Uso de CPU da máquina entre duas amostras, em % de todos os núcleos.
double systemCpuPercentBetween(const SystemCpuSample& a, const SystemCpuSample& b);

}  // namespace naar::platform
