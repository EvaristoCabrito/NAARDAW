// Testes do módulo platform/win.

#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>

#include "platform/win/paths.h"
#include "platform/win/process_stats.h"

using namespace naar::platform;

TEST_CASE("paths: pasta de dados padrão e sobrescrita") {
  const auto defaultDir = dataDir();
  CHECK(defaultDir.filename() == L"NAAR");
  CHECK(std::filesystem::is_directory(defaultDir));

  const auto custom = std::filesystem::temp_directory_path() / L"naar-test-dados-ção";
  setDataDirOverride(custom);
  CHECK(dataDir() == custom);
  CHECK(std::filesystem::is_directory(custom));
  setDataDirOverride({});
  CHECK(dataDir() == defaultDir);
  std::filesystem::remove_all(custom);
}

TEST_CASE("paths: a fonte Segoe UI está na pasta de fontes do sistema") {
  CHECK(std::filesystem::exists(fontsDir() / L"segoeui.ttf"));
}

TEST_CASE("paths: conversão para UTF-8") {
  CHECK(toUtf8(L"ação") == "a\xC3\xA7\xC3\xA3o");
  CHECK(toUtf8(L"").empty());
}

TEST_CASE("process_stats: CPU e memória do próprio processo") {
  const ProcessSample a = sampleProcess();
  CHECK(a.workingSetBytes > 0);
  CHECK(a.privateBytes > 0);
  CHECK(processCreationTime100ns() > 0);
  CHECK(processCreationTime100ns() <= a.wallTime100ns);

  // Ocupa ~100 ms de CPU em uma thread.
  const auto start = std::chrono::steady_clock::now();
  volatile std::uint64_t sink = 0;
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(100)) {
    sink = sink + 1;
  }
  const ProcessSample b = sampleProcess();
  const CpuUsage usage = cpuUsageBetween(a, b);
  CHECK(usage.percentOfOneCore > 50.0);
  CHECK(usage.percentOfOneCore < 150.0);
  CHECK(usage.percentOfMachine ==
        doctest::Approx(usage.percentOfOneCore / logicalProcessorCount()));
}
