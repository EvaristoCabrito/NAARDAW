// Varredura fora do processo com os plugins de teste (seção 6 e 15).

#include <doctest/doctest.h>

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>

#include "ofx_support.h"
#include "scanner/scanner.h"
#include "test_support.h"

using namespace naar;
using namespace naartest;
namespace fs = std::filesystem;

namespace {

void copyBundle(const char* name, const fs::path& dest) {
  fs::copy(pluginBundle(name), dest, fs::copy_options::recursive);
}

scanner::ScanConfig configFor(const fs::path& work, std::chrono::milliseconds timeout) {
  scanner::ScanConfig c;
  c.cacheFile = work / L"plugins.json";
  c.scanExe = scanExe();
  c.vst3Folders = {work / L"VST3"};
  c.timeout = timeout;
  return c;
}

const scanner::ModuleEntry* findByName(const scanner::PluginCache& cache, const char* file) {
  for (const scanner::ModuleEntry& m : cache.modules) {
    if (fs::path(m.path).filename() == file) {
      return &m;
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE("varredura: moduleinfo sem processo, plugin que cai e que trava vão para o bloqueio") {
  TempDir work("varredura");
  const fs::path vst3 = work.path() / L"VST3";
  fs::create_directories(vst3);
  copyBundle("naar-params", vst3 / L"naar-params.vst3");
  copyBundle("naar-latency", vst3 / L"naar-latency.vst3");
  copyBundle("naar-crash-scan", vst3 / L"naar-crash-scan.vst3");
  copyBundle("naar-hang-scan", vst3 / L"naar-hang-scan.vst3");
  {
    std::ofstream bogus(vst3 / L"nao-e-dll.vst3", std::ios::binary);
    bogus << "isto não é uma DLL";
  }

  const auto config = configFor(work.path(), std::chrono::milliseconds(3000));
  {
    scanner::Scanner s(config);
    CHECK_FALSE(s.loadCache());
    s.scanNow(false);
    // params tem moduleinfo.json: sem processo. Os outros 4 abrem naar-scan.
    CHECK(s.processesSpawned() == 4);
    const scanner::PluginCache cache = s.snapshot();
    REQUIRE(cache.modules.size() == 5);

    const auto* params = findByName(cache, "naar-params.vst3");
    REQUIRE(params != nullptr);
    CHECK(params->status == scanner::ModuleStatus::Ok);
    CHECK(params->source == "moduleinfo");
    REQUIRE(params->plugins.size() == 1);
    CHECK(params->plugins[0].isInstrument);

    const auto* latency = findByName(cache, "naar-latency.vst3");
    REQUIRE(latency != nullptr);
    CHECK(latency->status == scanner::ModuleStatus::Ok);
    CHECK(latency->source == "scan");
    REQUIRE(latency->plugins.size() == 1);
    CHECK(latency->plugins[0].mainInputChannels == 2);
    CHECK(latency->plugins[0].hasEditor == 1);

    const auto* crash = findByName(cache, "naar-crash-scan.vst3");
    REQUIRE(crash != nullptr);
    CHECK(crash->status == scanner::ModuleStatus::Blocked);
    CHECK(crash->reason.find("0xC0000005") != std::string::npos);

    const auto* hang = findByName(cache, "naar-hang-scan.vst3");
    REQUIRE(hang != nullptr);
    CHECK(hang->status == scanner::ModuleStatus::Blocked);
    MESSAGE("bloqueio por tempo: " << hang->reason);

    const auto* bogus = findByName(cache, "nao-e-dll.vst3");
    REQUIRE(bogus != nullptr);
    CHECK(bogus->status == scanner::ModuleStatus::Failed);
  }

  // Segunda abertura: nada é varrido de novo, nem a lista de bloqueio.
  {
    scanner::Scanner s(config);
    REQUIRE(s.loadCache());
    s.scanNow(false);
    CHECK(s.processesSpawned() == 0);
    CHECK(s.snapshot().modules.size() == 5);
  }

  // Binário alterado: só ele é varrido de novo.
  {
    const fs::path binary = scanner::vst3Binary(vst3 / L"naar-latency.vst3");
    fs::last_write_time(binary, fs::last_write_time(binary) + std::chrono::hours(1));
    scanner::Scanner s(config);
    REQUIRE(s.loadCache());
    s.scanNow(false);
    CHECK(s.processesSpawned() == 1);
  }

  // Módulo apagado sai do cache.
  {
    fs::remove_all(vst3 / L"naar-params.vst3");
    scanner::Scanner s(config);
    REQUIRE(s.loadCache());
    s.scanNow(false);
    CHECK(s.processesSpawned() == 0);
    CHECK(findByName(s.snapshot(), "naar-params.vst3") == nullptr);
  }

  // forget(): o bloqueado é tentado de novo (e continua bloqueado).
  {
    scanner::Scanner s(config);
    REQUIRE(s.loadCache());
    s.forget(findByName(s.snapshot(), "naar-crash-scan.vst3")->path);
    s.scanNow(false);
    CHECK(s.processesSpawned() == 1);
    CHECK(findByName(s.snapshot(), "naar-crash-scan.vst3")->status ==
          scanner::ModuleStatus::Blocked);
  }
}

TEST_CASE("varredura: 200 plugins terminam e a segunda abertura não varre") {
  TempDir work("varredura-200");
  const fs::path vst3 = work.path() / L"VST3";
  fs::create_directories(vst3);
  constexpr int kCount = 200;
  for (int i = 0; i < kCount; ++i) {
    // No VST3 o binário dentro do pacote tem o nome do pacote.
    const std::wstring name = std::format(L"naar-latency-{:03}", i);
    const fs::path bundle = vst3 / (name + L".vst3");
    copyBundle("naar-latency", bundle);
    const fs::path dir = bundle / L"Contents" / L"x86_64-win";
    fs::rename(dir / L"naar-latency.vst3", dir / (name + L".vst3"));
  }
  const auto config = configFor(work.path(), std::chrono::milliseconds(15000));

  const auto t0 = std::chrono::steady_clock::now();
  {
    scanner::Scanner s(config);
    s.loadCache();
    s.scanNow(false);
    CHECK(s.processesSpawned() == kCount);
    int ok = 0;
    std::string firstProblem;
    for (const scanner::ModuleEntry& m : s.snapshot().modules) {
      ok += m.status == scanner::ModuleStatus::Ok ? 1 : 0;
      if (m.status != scanner::ModuleStatus::Ok && firstProblem.empty()) {
        firstProblem = m.path + ": " + m.reason;
      }
    }
    CHECK_MESSAGE(ok == kCount, firstProblem);
  }
  const auto t1 = std::chrono::steady_clock::now();
  {
    scanner::Scanner s(config);
    REQUIRE(s.loadCache());
    s.scanNow(false);
    CHECK(s.processesSpawned() == 0);
    CHECK(s.snapshot().modules.size() == kCount);
  }
  const auto t2 = std::chrono::steady_clock::now();
  using ms = std::chrono::duration<double, std::milli>;
  MESSAGE(std::format("200 plugins: primeira varredura {:.0f} ms, segunda abertura {:.1f} ms",
                      ms(t1 - t0).count(), ms(t2 - t1).count()));
}

TEST_CASE("varredura: CLAP sempre em processo separado, com bloqueio do que cai e do que trava") {
  TempDir work("varredura-clap");
  const fs::path clap = work.path() / L"CLAP";
  fs::create_directories(clap / L"sub");
  fs::copy_file(clapPluginFile("naar-params"), clap / L"naar-params.clap");
  fs::copy_file(clapPluginFile("naar-latency"), clap / L"sub" / L"naar-latency.clap");
  fs::copy_file(clapPluginFile("naar-crash-scan"), clap / L"naar-crash-scan.clap");
  fs::copy_file(clapPluginFile("naar-hang-scan"), clap / L"naar-hang-scan.clap");

  scanner::ScanConfig config = configFor(work.path(), std::chrono::milliseconds(3000));
  config.clapFolders = {clap};
  {
    scanner::Scanner s(config);
    s.scanNow(false);
    CHECK(s.processesSpawned() == 4);  // CLAP não tem moduleinfo: todos abrem processo
    const scanner::PluginCache cache = s.snapshot();
    REQUIRE(cache.modules.size() == 4);

    const auto* params = findByName(cache, "naar-params.clap");
    REQUIRE(params != nullptr);
    CHECK(params->format == plugins::PluginFormat::Clap);
    CHECK(params->status == scanner::ModuleStatus::Ok);
    REQUIRE(params->plugins.size() == 1);
    CHECK(params->plugins[0].format == plugins::PluginFormat::Clap);
    CHECK(params->plugins[0].id == "org.naar.test.naar-params");
    CHECK(params->plugins[0].isInstrument);
    CHECK(params->plugins[0].hasEditor == 1);

    const auto* latency = findByName(cache, "naar-latency.clap");
    REQUIRE(latency != nullptr);  // achado na subpasta
    CHECK(latency->status == scanner::ModuleStatus::Ok);
    REQUIRE(latency->plugins.size() == 1);
    CHECK(latency->plugins[0].mainInputChannels == 2);

    const auto* crash = findByName(cache, "naar-crash-scan.clap");
    REQUIRE(crash != nullptr);
    CHECK(crash->status == scanner::ModuleStatus::Blocked);
    CHECK(crash->reason.find("caiu") != std::string::npos);

    const auto* hang = findByName(cache, "naar-hang-scan.clap");
    REQUIRE(hang != nullptr);
    CHECK(hang->status == scanner::ModuleStatus::Blocked);
    CHECK(hang->reason.find("travou") != std::string::npos);
  }
  // Segunda abertura: lê o cache e não abre nenhum processo.
  scanner::Scanner again(config);
  REQUIRE(again.loadCache());
  again.scanNow(false);
  CHECK(again.processesSpawned() == 0);
  CHECK(again.snapshot().modules.size() == 4);
}

TEST_CASE("varredura: OFX com Describe no naar-scan; o que cai vai para o bloqueio") {
  TempDir work("varredura-ofx");
  const fs::path ofxDir = work.path() / L"OFX";
  const fs::path bundles =
      test::ofxTestBinary().parent_path().parent_path().parent_path().parent_path();
  fs::create_directories(ofxDir / L"sub");
  fs::copy(bundles / L"naar-ofx-test.ofx.bundle", ofxDir / L"sub" / L"naar-ofx-test.ofx.bundle",
           fs::copy_options::recursive);
  fs::copy(bundles / L"naar-ofx-crash.ofx.bundle", ofxDir / L"naar-ofx-crash.ofx.bundle",
           fs::copy_options::recursive);
  fs::create_directories(ofxDir / L"falso.ofx.bundle" / L"Contents" / L"Win64");
  {
    std::ofstream bogus(ofxDir / L"falso.ofx.bundle" / L"Contents" / L"Win64" / L"falso.ofx",
                        std::ios::binary);
    bogus << "isto não é uma DLL";
  }

  scanner::ScanConfig config = configFor(work.path(), std::chrono::milliseconds(5000));
  config.ofxFolders = {ofxDir};
  {
    scanner::Scanner s(config);
    s.scanNow(false);
    CHECK(s.processesSpawned() == 3);
    const scanner::PluginCache cache = s.snapshot();
    REQUIRE(cache.modules.size() == 3);

    const auto* good = findByName(cache, "naar-ofx-test.ofx");
    REQUIRE(good != nullptr);
    CHECK(good->format == plugins::PluginFormat::Ofx);
    CHECK(good->status == scanner::ModuleStatus::Ok);
    CHECK(good->plugins.empty());  // nada para o áudio
    REQUIRE(good->effects.size() == 5);
    const ofx::PluginInfo* filter = nullptr;
    for (const ofx::PluginInfo& e : good->effects) {
      if (e.id == test::kOfxFilter) {
        filter = &e;
      }
    }
    REQUIRE(filter != nullptr);
    CHECK(filter->label == "NAAR Teste: Filtro");
    const auto* ctx = filter->find(video::EffectHost::Context::Filter);
    REQUIRE(ctx != nullptr);
    CHECK(ctx->params.size() == 6);  // página, valor, zerar, modo, rótulo, centro

    const auto* crash = findByName(cache, "naar-ofx-crash.ofx");
    REQUIRE(crash != nullptr);
    CHECK(crash->status == scanner::ModuleStatus::Blocked);

    const auto* bogus = findByName(cache, "falso.ofx");
    REQUIRE(bogus != nullptr);
    CHECK(bogus->status == scanner::ModuleStatus::Failed);
  }
  // O cache guarda os parâmetros: a segunda abertura lê igual, sem processo.
  scanner::Scanner again(config);
  REQUIRE(again.loadCache());
  again.scanNow(false);
  CHECK(again.processesSpawned() == 0);
  const scanner::PluginCache cache = again.snapshot();
  const auto* good = findByName(cache, "naar-ofx-test.ofx");
  REQUIRE(good != nullptr);
  std::vector<ofx::PluginInfo> direct;
  std::string error;
  REQUIRE(ofx::describeBinary(test::ofxTestBinary(), &direct, &error));
  REQUIRE(good->effects.size() == direct.size());
  for (std::size_t i = 0; i < direct.size(); ++i) {
    CHECK(good->effects[i].contexts == direct[i].contexts);
  }
}
