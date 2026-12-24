#include "platform/win/process_stats.h"

#include <windows.h>
#include <psapi.h>

namespace naar::platform {
namespace {

std::uint64_t toU64(const FILETIME& ft) {
  return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

}  // namespace

ProcessSample sampleProcess() {
  ProcessSample s;
  FILETIME creation{};
  FILETIME exit{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
    s.cpuTime100ns = toU64(kernel) + toU64(user);
  }
  s.wallTime100ns = systemTimeNow100ns();
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                           sizeof(counters))) {
    s.workingSetBytes = counters.WorkingSetSize;
    s.privateBytes = counters.PrivateUsage;
  }
  return s;
}

std::uint64_t processCreationTime100ns() {
  FILETIME creation{};
  FILETIME exit{};
  FILETIME kernel{};
  FILETIME user{};
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
    return 0;
  }
  return toU64(creation);
}

std::uint64_t systemTimeNow100ns() {
  FILETIME now{};
  GetSystemTimePreciseAsFileTime(&now);
  return toU64(now);
}

double msSinceProcessStart() {
  return static_cast<double>(systemTimeNow100ns() - processCreationTime100ns()) / 10000.0;
}

unsigned logicalProcessorCount() {
  const DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
  return n == 0 ? 1u : static_cast<unsigned>(n);
}

CpuUsage cpuUsageBetween(const ProcessSample& a, const ProcessSample& b) {
  CpuUsage usage;
  if (b.wallTime100ns <= a.wallTime100ns || b.cpuTime100ns < a.cpuTime100ns) {
    return usage;
  }
  const double cpu = static_cast<double>(b.cpuTime100ns - a.cpuTime100ns);
  const double wall = static_cast<double>(b.wallTime100ns - a.wallTime100ns);
  usage.percentOfOneCore = 100.0 * cpu / wall;
  usage.percentOfMachine = usage.percentOfOneCore / logicalProcessorCount();
  return usage;
}

SystemCpuSample sampleSystemCpu() {
  SystemCpuSample s;
  FILETIME idle{};
  FILETIME kernel{};
  FILETIME user{};
  if (GetSystemTimes(&idle, &kernel, &user)) {
    s.total100ns = toU64(kernel) + toU64(user);  // o tempo de núcleo inclui o ocioso
    s.busy100ns = s.total100ns - toU64(idle);
  }
  return s;
}

double systemCpuPercentBetween(const SystemCpuSample& a, const SystemCpuSample& b) {
  if (b.total100ns <= a.total100ns || b.busy100ns < a.busy100ns) {
    return 0.0;
  }
  return 100.0 * static_cast<double>(b.busy100ns - a.busy100ns) /
         static_cast<double>(b.total100ns - a.total100ns);
}

}  // namespace naar::platform
