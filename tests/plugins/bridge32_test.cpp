// Ponte de 32 bits (etapa 9, D-107): plugins VST3 e CLAP de 32 bits são lidos
// pelo naar-scan32.exe e tocam no naar-plughost32.exe, atrás da mesma
// IPluginInstance dos plugins isolados de 64 bits.

#include <doctest/doctest.h>

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "model/edits.h"
#include "model/project.h"
#include "platform/win/paths.h"
#include "plugins/module_arch.h"
#include "render_support.h"
#include "sandbox/sandboxed_instance.h"
#include "scanner/scanner.h"
#include "test_support.h"
#include "ui/session.h"

#if NAAR_HAS_BRIDGE32

using namespace naar;
using namespace naartest;
namespace fs = std::filesystem;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 128;

fs::path plughost32() {
  return sandbox::plughost32Beside(fs::path(NAAR_PLUGHOST_EXE));
}

const scanner::ModuleEntry* findModule(const scanner::PluginCache& cache, const fs::path& path) {
  for (const scanner::ModuleEntry& m : cache.modules) {
    if (fs::path(platform::fromUtf8Path(m.path)) == path) {
      return &m;
    }
  }
  return nullptr;
}

// Os naar-plughost32.exe filhos deste processo, e se cada um é x86.
std::vector<std::pair<DWORD, bool>> plughost32Children() {
  std::vector<std::pair<DWORD, bool>> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) {
    return out;
  }
  PROCESSENTRY32W e{};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
    if (e.th32ParentProcessID != GetCurrentProcessId() ||
        _wcsicmp(e.szExeFile, L"naar-plughost32.exe") != 0) {
      continue;
    }
    bool x86 = false;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID)) {
      USHORT process = IMAGE_FILE_MACHINE_UNKNOWN;
      USHORT native = IMAGE_FILE_MACHINE_UNKNOWN;
      x86 = IsWow64Process2(h, &process, &native) != FALSE && process == IMAGE_FILE_MACHINE_I386;
      CloseHandle(h);
    }
    out.emplace_back(e.th32ProcessID, x86);
  }
  CloseHandle(snap);
  return out;
}

// Ganho 0,75 e 60 blocos com uma nota no bloco 10; devolve o canal esquerdo.
// Offline: o bloco espera a resposta do plughost32, para uma máquina lenta não
// calar um bloco pelo prazo do tempo real (ver sandbox_test.cpp).
std::vector<float> playNote(plugins::IPluginInstance& p) {
  REQUIRE(p.prepare(kRate, kBlock, plugins::ProcessMode::Offline));
  p.setParam(p.paramInfo(0).id, 0.75);
  std::vector<plugins::PluginEvent> store(8);
  plugins::EventBuffer events{store.data(), 0, static_cast<std::uint32_t>(store.size())};
  std::vector<plugins::PluginEvent> outStore(64);
  plugins::EventBuffer outEvents{outStore.data(), 0, static_cast<std::uint32_t>(outStore.size())};
  std::vector<plugins::ParamChange> paramStore(64);
  plugins::ParamChangeBuffer outParams{paramStore.data(), 0,
                                       static_cast<std::uint32_t>(paramStore.size())};
  plugins::TransportInfo transport;
  transport.sampleRate = kRate;
  StereoBuffers in(kBlock);
  StereoBuffers out(kBlock);
  std::vector<float> left;
  for (int n = 0; n < 60; ++n) {
    events.clear();
    if (n == 10) {
      plugins::PluginEvent on;
      on.type = plugins::PluginEvent::Type::NoteOn;
      on.data1 = 69;
      on.value = 0.8f;
      on.sampleOffset = 33;
      on.noteId = 1;
      events.push(on);
    }
    const float* inputs[2] = {in.left.data(), in.right.data()};
    plugins::ProcessBlock b;
    b.inputs = inputs;
    b.numInputChannels = 2;
    b.outputs = out.ptrs;
    b.numOutputChannels = 2;
    b.numFrames = kBlock;
    b.inEvents = &events;
    b.outEvents = &outEvents;
    b.outParams = &outParams;
    b.transport = &transport;
    outEvents.clear();
    outParams.clear();
    p.process(b);
    left.insert(left.end(), out.left.begin(), out.left.end());
  }
  return left;
}

void pumpSession(ui::Session& s, int blocks) {
  StereoBuffers out(kBlock);
  for (int i = 0; i < blocks; ++i) {
    s.engine().process(platform::AudioInputBlock{}, out.ptrs, 2, kBlock);
    s.tick();
  }
}

template <typename Pred>
bool pumpUntil(ui::Session& s, Pred done, double seconds) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) {
      return false;
    }
    pumpSession(s, 1);
    Sleep(1);
  }
  return true;
}

}  // namespace

TEST_CASE(
    "ponte de 32 bits (etapa 9): o naar-scan32.exe lê os plugins de 32 bits, que tocam no "
    "naar-plughost32.exe igual aos de 64 bits") {
  const fs::path vst3x86 = fs::path(NAAR_TEST_VST3_X86_DIR);
  const fs::path clapx86 = fs::path(NAAR_TEST_CLAP_X86_DIR);
  TempDir work("ponte32");
  const fs::path vst3 = work.path() / L"VST3";
  const fs::path clap = work.path() / L"CLAP";
  fs::create_directories(vst3);
  fs::create_directories(clap);
  for (const wchar_t* name : {L"naar-params.vst3", L"naar-crash.vst3", L"naar-crash-scan.vst3"}) {
    fs::copy(vst3x86 / name, vst3 / name, fs::copy_options::recursive);
  }
  for (const wchar_t* name : {L"naar-params.clap", L"naar-crash-scan.clap"}) {
    fs::copy_file(clapx86 / name, clap / name);
  }
  // Um de 64 bits na mesma pasta: continua com o naar-scan.exe.
  fs::copy(pluginBundle("naar-latency"), vst3 / L"naar-latency.vst3", fs::copy_options::recursive);

  // A arquitetura vem do cabeçalho PE, sem carregar a DLL.
  using plugins::ModuleArch;
  using plugins::PluginFormat;
  CHECK(plugins::peArch(scanExe()) == ModuleArch::X64);
  CHECK(plugins::peArch(plugins::bridge32Dir(scanExe().parent_path()) / L"naar-scan32.exe") ==
        ModuleArch::X86);
  CHECK(plugins::peArch(plughost32()) == ModuleArch::X86);
  CHECK(plugins::isModule32(PluginFormat::Vst3, vst3 / L"naar-params.vst3"));
  CHECK(plugins::isModule32(PluginFormat::Clap, clap / L"naar-params.clap"));
  CHECK_FALSE(plugins::isModule32(PluginFormat::Vst3, vst3 / L"naar-latency.vst3"));
  CHECK_FALSE(plugins::isModule32(PluginFormat::Vst3, work.path() / L"nao-existe.vst3"));

  scanner::ScanConfig config;
  config.cacheFile = work.path() / L"plugins.json";
  config.scanExe = scanExe();  // o naar-scan32.exe fica ao lado
  config.vst3Folders = {vst3};
  config.clapFolders = {clap};
  config.timeout = std::chrono::milliseconds(15000);
  scanner::Scanner scan(config);
  scan.scanNow(false);
  CHECK(scan.processesSpawned() == 6);
  const scanner::PluginCache cache = scan.snapshot();
  REQUIRE(cache.modules.size() == 6);

  // Plugin que cai na varredura de 32 bits vai para o bloqueio, como no de 64.
  for (const fs::path& blocked : {vst3 / L"naar-crash-scan.vst3", clap / L"naar-crash-scan.clap"}) {
    const scanner::ModuleEntry* m = findModule(cache, blocked);
    REQUIRE(m != nullptr);
    CHECK(m->status == scanner::ModuleStatus::Blocked);
  }
  const scanner::ModuleEntry* latency = findModule(cache, vst3 / L"naar-latency.vst3");
  REQUIRE(latency != nullptr);
  CHECK(latency->status == scanner::ModuleStatus::Ok);

  std::vector<plugins::PluginDescription> found;
  for (const fs::path& ok :
       {vst3 / L"naar-params.vst3", clap / L"naar-params.clap", vst3 / L"naar-crash.vst3"}) {
    const scanner::ModuleEntry* m = findModule(cache, ok);
    REQUIRE(m != nullptr);
    CHECK(m->status == scanner::ModuleStatus::Ok);
    CHECK(m->source == "scan");
    REQUIRE(m->plugins.size() == 1);
    found.push_back(m->plugins[0]);
  }
  CHECK(found[0].isInstrument);
  CHECK(found[1].isInstrument);

  SUBCASE("toca no naar-plughost32.exe com o mesmo som do plugin de 64 bits") {
    const plugins::PluginDescription x64[2] = {loadTestPlugin("naar-params")->description(),
                                               testClapDescription("naar-params")};
    for (int i = 0; i < 2; ++i) {
      const plugins::PluginDescription& d = found[static_cast<std::size_t>(i)];
      std::string error;
      // Nem o NAAR nem o naar-plughost.exe (64 bits) carregam a DLL de 32 bits.
      CHECK(plugins::createPluginInstance(d, &error) == nullptr);
      CHECK(sandbox::createSandboxedInstance(d, fs::path(NAAR_PLUGHOST_EXE), &error) == nullptr);

      error.clear();
      auto bridged = sandbox::createSandboxedInstance(d, plughost32(), &error);
      REQUIRE_MESSAGE(bridged != nullptr, error);
      const auto children = plughost32Children();
      REQUIRE(children.size() == 1);
      CHECK(children[0].second);  // processo x86 (WOW64)
      CHECK(bridged->editorInOwnWindow());
      CHECK(bridged->paramCount() > 1);

      auto local = plugins::createPluginInstance(x64[i], &error);
      REQUIRE_MESSAGE(local != nullptr, error);
      const std::vector<float> a = playNote(*local);
      const std::vector<float> b = playNote(*bridged);
      REQUIRE(a.size() == b.size());
      float peak = 0.0f;
      float diff = 0.0f;
      for (std::size_t k = 0; k < a.size(); ++k) {
        peak = std::max(peak, std::fabs(b[k]));
        diff = std::max(diff, std::fabs(a[k] - b[k]));
      }
      MESSAGE(d.name << " (" << std::string(plugins::formatName(d.format)) << ", 32 bits): pico "
                     << peak << ", maior diferença para o de 64 bits " << diff);
      CHECK(peak > 0.05f);
      CHECK(diff < 1e-4f);  // o mesmo código; só a biblioteca matemática muda
      CHECK_FALSE(bridged->crashed());

      // O estado salvo no plughost32 abre no plugin de 64 bits.
      auto fresh = plugins::createPluginInstance(x64[i], &error);
      REQUIRE_MESSAGE(fresh != nullptr, error);
      REQUIRE(fresh->loadState(bridged->saveState()));
      CHECK(fresh->paramValue(fresh->paramInfo(0).id) == doctest::Approx(0.75));
    }
    CHECK(plughost32Children().empty());
  }

  SUBCASE("na sessão: sempre isolado no naar-plughost32.exe; a queda só derruba o slot") {
    TempDir dir("sessao-ponte32");
    {
      ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
      s.setIsolation(fs::path(NAAR_PLUGHOST_EXE), {});
      s.prepareAudio(kRate, kBlock, 0);
      const auto wav = dir.path() / "fonte.wav";
      writeWavFloat(wav, noise(static_cast<std::size_t>(kRate) * 10, 9), static_cast<int>(kRate),
                    2);
      model::Id track = model::kNoId;
      std::string error;
      s.edit("trilha", [&](model::Transaction& tx) {
        track = model::edits::addTrack(tx, model::TrackKind::Audio, "T", 99);
        model::Clip c;
        c.media = s.importMedia(tx, wav, &error);
        c.length = samplesToFlicks(static_cast<std::int64_t>(kRate) * 10, static_cast<int>(kRate));
        model::edits::addClip(tx, track, c);
      });
      REQUIRE_MESSAGE(error.empty(), error);
      const model::Id slot = s.insertPlugin(track, 0, found[2], &error);
      REQUIRE_MESSAGE(slot != model::kNoId, error);
      CHECK(s.slot32Bit(slot));
      CHECK(s.slotSandboxed(slot));
      CHECK(plughost32Children().size() == 1);

      // "Isolado" desmarcado não tira um plugin de 32 bits do plughost32.
      s.setSandboxed(track, slot, false);
      pumpSession(s, 8);
      CHECK(s.slotSandboxed(slot));
      REQUIRE(s.instance(slot) != nullptr);
      CHECK(s.instance(slot)->editorInOwnWindow());

      s.play();
      s.instance(slot)->setParam(1, 0.005);  // cai no 5º bloco
      REQUIRE(pumpUntil(s, [&] { return s.slotCrashed(slot); }, 10.0));
      CHECK(s.slotError(slot).starts_with("plugin caiu"));
      pumpSession(s, 20);  // o NAAR segue tocando

      s.reloadPlugin(slot);
      REQUIRE(pumpUntil(s, [&] { return !s.slotCrashed(slot); }, 10.0));
      CHECK(s.slot32Bit(slot));
      CHECK(s.slotSandboxed(slot));
      s.stop();
      s.shutdown();
    }
    CHECK(plughost32Children().empty());
  }
}

#endif
