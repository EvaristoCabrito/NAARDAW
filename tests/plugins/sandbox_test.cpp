// Plugins isolados em naar-plughost.exe (etapa 4, seção 6 "Isolamento"):
// mesmo comportamento que no processo, queda e travamento só derrubam o
// próprio slot (critério 2) e o custo do isolamento (critério 3).

#include <doctest/doctest.h>

#include <windows.h>
#include <avrt.h>
#include <intrin.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <set>
#include <thread>

#include "audio/graph_builder.h"
#include "model/edits.h"
#include "model/project.h"
#include "render_support.h"
#include "sandbox/sandboxed_instance.h"
#include "test_support.h"
#include "ui/session.h"

using namespace naar;
using namespace naartest;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 128;

std::filesystem::path plughostExe() {
  return std::filesystem::path(NAAR_PLUGHOST_EXE);
}

plugins::PluginDescription vst3Description(const char* name) {
  auto probe = loadTestPlugin(name);
  REQUIRE(probe != nullptr);
  return probe->description();
}

std::unique_ptr<plugins::IPluginInstance> isolated(const plugins::PluginDescription& d) {
  std::string error;
  auto p = sandbox::createSandboxedInstance(d, plughostExe(), &error);
  REQUIRE_MESSAGE(p != nullptr, error);
  return p;
}

// Processos naar-plughost.exe abertos por este processo.
std::set<DWORD> plughostChildren() {
  std::set<DWORD> out;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) {
    return out;
  }
  PROCESSENTRY32W e{};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
    if (e.th32ParentProcessID == GetCurrentProcessId() &&
        _wcsicmp(e.szExeFile, L"naar-plughost.exe") == 0) {
      out.insert(e.th32ProcessID);
    }
  }
  CloseHandle(snap);
  return out;
}

// Cria isolado e devolve também o processo novo.
std::unique_ptr<plugins::IPluginInstance> isolatedWithProcess(const plugins::PluginDescription& d,
                                                              HANDLE* process) {
  const std::set<DWORD> before = plughostChildren();
  auto p = isolated(d);
  std::set<DWORD> after = plughostChildren();
  for (DWORD pid : before) {
    after.erase(pid);
  }
  REQUIRE(after.size() == 1);
  *process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                         *after.begin());
  REQUIRE(*process != nullptr);
  return p;
}

struct Block {
  Block() : in(kBlock), out(kBlock) {
    for (int i = 0; i < kBlock; ++i) {
      in.left[static_cast<std::size_t>(i)] = std::sin(0.05f * static_cast<float>(i));
      in.right[static_cast<std::size_t>(i)] = std::cos(0.03f * static_cast<float>(i));
    }
    events.data = eventStore.data();
    events.capacity = static_cast<std::uint32_t>(eventStore.size());
    outEvents.data = outEventStore.data();
    outEvents.capacity = static_cast<std::uint32_t>(outEventStore.size());
    params.data = paramStore.data();
    params.capacity = static_cast<std::uint32_t>(paramStore.size());
    outParams.data = outParamStore.data();
    outParams.capacity = static_cast<std::uint32_t>(outParamStore.size());
    transport.sampleRate = kRate;
  }
  void run(plugins::IPluginInstance& p) {
    const float* inputs[2] = {in.left.data(), in.right.data()};
    plugins::ProcessBlock b;
    b.inputs = inputs;
    b.numInputChannels = 2;
    b.outputs = out.ptrs;
    b.numOutputChannels = 2;
    b.numFrames = kBlock;
    b.inEvents = &events;
    b.outEvents = &outEvents;
    b.inParams = &params;
    b.outParams = &outParams;
    b.transport = &transport;
    outEvents.clear();
    outParams.clear();
    p.process(b);
  }
  StereoBuffers in;
  StereoBuffers out;
  std::array<plugins::PluginEvent, 64> eventStore{};
  std::array<plugins::PluginEvent, 64> outEventStore{};
  std::array<plugins::ParamChange, 64> paramStore{};
  std::array<plugins::ParamChange, 64> outParamStore{};
  plugins::EventBuffer events;
  plugins::EventBuffer outEvents;
  plugins::ParamChangeBuffer params;
  plugins::ParamChangeBuffer outParams;
  plugins::TransportInfo transport;
};

float maxAbs(const StereoBuffers& b) {
  float m = 0.0f;
  for (std::size_t i = 0; i < b.left.size(); ++i) {
    m = std::max({m, std::fabs(b.left[i]), std::fabs(b.right[i])});
  }
  return m;
}

float maxDiff(const StereoBuffers& a, const StereoBuffers& b) {
  float m = 0.0f;
  for (std::size_t i = 0; i < a.left.size(); ++i) {
    m = std::max({m, std::fabs(a.left[i] - b.left[i]), std::fabs(a.right[i] - b.right[i])});
  }
  return m;
}

// Mesmo plugin no processo e isolado: mesmo som bloco a bloco (nenhum bloco de
// latência a mais), mesmos parâmetros, eventos e estado.
void checkEquivalent(const plugins::PluginDescription& d) {
  std::string error;
  auto local = plugins::createPluginInstance(d, &error);
  REQUIRE_MESSAGE(local != nullptr, error);
  auto iso = isolated(d);
  CHECK(iso->paramCount() == local->paramCount());
  for (std::uint32_t i = 0; i < std::min<std::uint32_t>(local->paramCount(), 4); ++i) {
    CHECK(iso->paramInfo(i).name == local->paramInfo(i).name);
    CHECK(iso->paramValue(iso->paramInfo(i).id) == local->paramValue(local->paramInfo(i).id));
  }
  CHECK(iso->hasEditor() == local->hasEditor());
  // Offline: o mesmo caminho do tempo real, mas o bloco espera a resposta. Em
  // tempo real, um bloco que passa de 2 períodos sai mudo e o seguinte nem vai
  // ao plugin (de propósito, seção 6); numa máquina lenta (Debug no CI) isso
  // atrasaria o som isolado em um bloco e a comparação amostra a amostra
  // falharia sem defeito nenhum. O prazo do tempo real tem testes próprios
  // ("critério 2, tocando").
  REQUIRE(local->prepare(kRate, kBlock, plugins::ProcessMode::Offline));
  REQUIRE(iso->prepare(kRate, kBlock, plugins::ProcessMode::Offline));
  CHECK(iso->latencySamples() == local->latencySamples());
  CHECK(iso->busLayout().outputs.size() == local->busLayout().outputs.size());

  const std::uint32_t gain = local->paramInfo(0).id;
  Block a;
  Block b;
  float worst = 0.0f;
  float loudest = 0.0f;
  std::uint32_t localEvents = 0;
  std::uint32_t isoEvents = 0;
  for (int n = 0; n < 200; ++n) {
    if (n == 20) {
      local->setParam(gain, 0.5);
      iso->setParam(gain, 0.5);
    }
    a.events.clear();
    b.events.clear();
    if (n == 40) {
      plugins::PluginEvent on;
      on.type = plugins::PluginEvent::Type::NoteOn;
      on.data1 = 60;
      on.value = 0.8f;
      on.sampleOffset = 17;
      a.events.push(on);
      b.events.push(on);
    }
    a.params.clear();
    b.params.clear();
    if (n == 60) {
      a.params.push({gain, 5, 0.25});
      b.params.push({gain, 5, 0.25});
    }
    a.run(*local);
    b.run(*iso);
    worst = std::max(worst, maxDiff(a.out, b.out));
    loudest = std::max(loudest, maxAbs(a.out));
    localEvents += a.outEvents.count + a.outParams.count;
    isoEvents += b.outEvents.count + b.outParams.count;
  }
  MESSAGE(d.name << " (" << std::string(plugins::formatName(d.format)) << "): pico " << loudest
                 << ", maior diferença " << worst);
  CHECK(loudest > 0.1f);
  CHECK(worst == 0.0f);
  CHECK(isoEvents == localEvents);
  CHECK_FALSE(iso->crashed());

  local->idle();
  iso->idle();
  CHECK(iso->paramValue(gain) == doctest::Approx(local->paramValue(gain)));
  CHECK(!iso->paramText(gain, 0.5).empty());

  // Estado salvo isolado abre no processo, e vice-versa. O valor entra no
  // estado do processador no bloco seguinte, como no processo.
  a.params.clear();
  b.params.clear();
  iso->setParam(gain, 0.125);
  b.run(*iso);
  const std::vector<std::uint8_t> state = iso->saveState();
  REQUIRE_FALSE(state.empty());
  REQUIRE(local->loadState(state));
  CHECK(local->paramValue(gain) == doctest::Approx(0.125));
  local->setParam(gain, 0.75);
  a.run(*local);
  REQUIRE(iso->loadState(local->saveState()));
  CHECK(iso->paramValue(gain) == doctest::Approx(0.75));
  iso->release();
  CHECK_FALSE(iso->isPrepared());
}

}  // namespace

TEST_CASE("isolado: VST3 e CLAP tocam igual ao processo, sem bloco de latência a mais") {
  checkEquivalent(vst3Description("naar-params"));
  checkEquivalent(testClapDescription("naar-params"));
}

TEST_CASE("isolado: plugin que não existe falha com mensagem, sem processo sobrando") {
  plugins::PluginDescription d = testClapDescription("naar-params");
  d.path += ".nao-existe";
  std::string error;
  auto p = sandbox::createSandboxedInstance(d, plughostExe(), &error);
  CHECK(p == nullptr);
  CHECK_FALSE(error.empty());
  MESSAGE(error);
  const std::set<DWORD> left = plughostChildren();
  CHECK(left.empty());
}

TEST_CASE("isolado: editor em janela própria do plughost, com a janela do NAAR como dona") {
  HWND owner = CreateWindowExW(0, L"STATIC", L"dona", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, nullptr,
                               nullptr, GetModuleHandleW(nullptr), nullptr);
  REQUIRE(owner != nullptr);
  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(testClapDescription("naar-params"), &process);
  REQUIRE(iso->editorInOwnWindow());
  REQUIRE(iso->hasEditor());
  REQUIRE(iso->openEditor(owner, 1.0f));
  CHECK(iso->editorOpen());

  // A janela é do plughost e tem a do NAAR como dona.
  struct Find {
    DWORD pid;
    HWND found;
  } find{GetProcessId(process), nullptr};
  EnumWindows(
      [](HWND w, LPARAM lp) -> BOOL {
        auto* f = reinterpret_cast<Find*>(lp);  // NOLINT
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == f->pid && IsWindowVisible(w)) {
          f->found = w;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&find));  // NOLINT
  REQUIRE(find.found != nullptr);
  CHECK(GetWindow(find.found, GW_OWNER) == owner);

  // O usuário fecha a janela: idle() vê.
  PostMessageW(find.found, WM_CLOSE, 0, 0);
  bool closed = false;
  for (int i = 0; i < 100 && !closed; ++i) {
    iso->idle();
    closed = !iso->editorOpen();
    if (!closed) {
      Sleep(10);
    }
  }
  CHECK(closed);
  CHECK(IsWindow(find.found) == FALSE);

  // Abre de novo e fecha pelo NAAR.
  REQUIRE(iso->openEditor(owner, 1.0f));
  iso->closeEditor();
  CHECK_FALSE(iso->editorOpen());
  CHECK_FALSE(iso->crashed());
  iso.reset();
  CHECK(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0);
  CloseHandle(process);
  DestroyWindow(owner);
}

TEST_CASE("isolado: plugin que cai no plughost derruba só o próprio slot") {
  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(vst3Description("naar-crash"), &process);
  iso->setParam(1, 0.005);  // cai no 5º bloco
  // Offline: todo bloco chega ao plugin, que cai no 5º mesmo numa máquina lenta
  // (em tempo real, blocos atrasados nem vão ao plugin).
  REQUIRE(iso->prepare(kRate, kBlock, plugins::ProcessMode::Offline));
  Block b;
  for (int n = 0; n < 20; ++n) {
    b.run(*iso);
  }
  REQUIRE(iso->crashed());
  CHECK(iso->crashCode() == 0xC0000005u);
  CHECK(maxAbs(b.out) == 0.0f);
  // Caído, nenhuma chamada vai ao plugin; idle() encerra o processo.
  CHECK(iso->saveState().empty());
  iso->idle();
  CHECK(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0);
  CloseHandle(process);
}

TEST_CASE("isolado: o processo do plugin fecha no meio da reprodução, o NAAR segue") {
  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(testClapDescription("naar-params"), &process);
  REQUIRE(iso->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Block b;
  b.run(*iso);
  CHECK(maxAbs(b.out) > 0.1f);
  REQUIRE(TerminateProcess(process, 1));
  WaitForSingleObject(process, 5000);
  b.run(*iso);
  CHECK(iso->crashed());
  CHECK(iso->crashCode() == plugins::kCrashProcessLost);
  CHECK(maxAbs(b.out) == 0.0f);
  iso->idle();
  iso.reset();  // sem travar no destrutor
  CloseHandle(process);
}

TEST_CASE("critério 2, exportando: plugin travado isolado só cala o próprio slot") {
  using namespace naar::model;
  Project project = makeEmptyProject();
  TempFolder dir("isolado");
  const std::size_t frames = static_cast<std::size_t>(kRate) * 2;
  const Stereo src = noise(frames, 91);
  writeWavFloat(dir.path() / "fonte.wav", src, static_cast<int>(kRate), 2);
  Id media = kNoId;
  {
    Transaction tx(project, "mídia");
    media = edits::addMedia(tx, probe(dir.path() / "fonte.wav"));
  }
  Id hungTrack = kNoId;
  Id slot = kNoId;
  for (int t = 0; t < 2; ++t) {
    Transaction tx(project, "trilha");
    const Id track = edits::addTrack(tx, TrackKind::Audio, "T", 99);
    Clip c;
    c.media = media;
    c.length = samplesToFlicks(static_cast<std::int64_t>(frames), static_cast<int>(kRate));
    edits::addClip(tx, track, c);
    if (t == 0) {
      hungTrack = track;
      PluginSlot s;
      s.name = "naar-hang";
      s.sandboxed = true;
      slot = edits::insertPlugin(tx, track, 0, s);
    }
  }
  REQUIRE(hungTrack != kNoId);

  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(vst3Description("naar-hang"), &process);
  iso->setParam(1, 0.1);  // trava no 100º bloco
  // Exportando, cada bloco espera o plughost: nada some antes de travar.
  // Blocos de 120: os pedaços de 480 do render dividem certo.
  constexpr int kRenderBlock = 120;
  REQUIRE(iso->prepare(kRate, kRenderBlock, plugins::ProcessMode::Offline));

  RenderOptions o;
  o.block = static_cast<std::uint32_t>(kRenderBlock);
  o.plugin = [&](Id s) { return s == slot ? iso.get() : nullptr; };
  const auto t0 = std::chrono::steady_clock::now();
  const Stereo out = naartest::render(project, frames, o);
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  // Antes de travar: as duas trilhas. Depois: só a outra, sem buraco.
  const std::size_t hangAt = std::size_t{99} * kRenderBlock;
  float before = 0.0f;
  float after = 0.0f;
  std::size_t firstOff = frames;
  for (std::size_t i = 0; i < frames; ++i) {
    if (firstOff == frames && std::fabs(out.left[i] - 2.0f * src.left[i]) > 1e-5f) {
      firstOff = i;
    }
    if (i < hangAt) {
      before = std::max(before, std::fabs(out.left[i] - 2.0f * src.left[i]));
    } else {
      after = std::max(after, std::fabs(out.left[i] - src.left[i]));
    }
  }
  MESSAGE("render de 2 s com o plugin travado: "
          << seconds << " s; erro antes " << before << ", depois " << after
          << "; só a outra trilha desde o quadro " << firstOff);
  CHECK(firstOff == hangAt);
  CHECK(before < 1e-5f);
  CHECK(after < 1e-5f);
  CHECK(iso->crashed());
  CHECK(iso->crashCode() == plugins::kCrashHung);
  iso->idle();  // encerra o processo travado
  CHECK(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0);
  CloseHandle(process);
}

namespace {

// Relógio de blocos em tempo real (relógio de espera de alta resolução).
class Pacer {
 public:
  Pacer() {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_ALL_ACCESS);
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    freq_ = static_cast<double>(f.QuadPart);
    QueryPerformanceCounter(&start_);
  }
  ~Pacer() { CloseHandle(timer_); }
  Pacer(const Pacer&) = delete;
  Pacer& operator=(const Pacer&) = delete;
  void waitBlock(int n) {
    const double due = n * kBlock / kRate;
    const double remaining = due - now();
    if (remaining > 0.0) {
      LARGE_INTEGER d;
      d.QuadPart = -static_cast<LONGLONG>(remaining * 1e7);
      SetWaitableTimer(timer_, &d, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer_, INFINITE);
    }
  }
  double now() const {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart - start_.QuadPart) / freq_;
  }

 private:
  HANDLE timer_;
  double freq_ = 1.0;
  LARGE_INTEGER start_{};
};

// Frequência do contador de ciclos (QueryThreadCycleTime usa o TSC).
double cycleFrequency() {
  LARGE_INTEGER f;
  LARGE_INTEGER a;
  LARGE_INTEGER b;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&a);
  const std::uint64_t c0 = __rdtsc();
  Sleep(200);
  const std::uint64_t c1 = __rdtsc();
  QueryPerformanceCounter(&b);
  return static_cast<double>(c1 - c0) * static_cast<double>(f.QuadPart) /
         static_cast<double>(b.QuadPart - a.QuadPart);
}

struct Cost {
  double meanWall = 0.0;  // s por bloco, dentro de process()
  double maxWall = 0.0;
  double cpu = 0.0;  // s de CPU por bloco (esta thread + o plughost)
};

Cost measure(plugins::IPluginInstance& p, HANDLE child, double cyclesPerSecond, int blocks) {
  DWORD task = 0;
  HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
  Block b;
  Pacer pacer;
  const int warm = 100;
  double total = 0.0;
  double worst = 0.0;
  ULONG64 thread0 = 0;
  ULONG64 child0 = 0;
  for (int n = 0; n < warm + blocks; ++n) {
    if (n == warm) {
      QueryThreadCycleTime(GetCurrentThread(), &thread0);
      if (child != nullptr) {
        QueryProcessCycleTime(child, &child0);
      }
    }
    pacer.waitBlock(n);
    const double t = pacer.now();
    b.run(p);
    const double dt = pacer.now() - t;
    if (n >= warm) {
      total += dt;
      worst = std::max(worst, dt);
    }
  }
  ULONG64 thread1 = 0;
  ULONG64 child1 = 0;
  QueryThreadCycleTime(GetCurrentThread(), &thread1);
  if (child != nullptr) {
    QueryProcessCycleTime(child, &child1);
  }
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
  Cost c;
  c.meanWall = total / blocks;
  c.maxWall = worst;
  // O laço espera no relógio: os ciclos desta thread fora de process() são do
  // próprio laço, iguais nas duas medições.
  c.cpu = static_cast<double>((thread1 - thread0) + (child1 - child0)) / cyclesPerSecond / blocks;
  return c;
}

}  // namespace

TEST_CASE("critério 3: isolar custa no máximo 1 bloco de latência e menos de 3% de CPU") {
  const double cps = cycleFrequency();
  const plugins::PluginDescription d = vst3Description("naar-params");
  std::string error;
  auto local = plugins::createPluginInstance(d, &error);
  REQUIRE(local != nullptr);
  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(d, &process);
  REQUIRE(local->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  REQUIRE(iso->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  // Latência: o mesmo número de amostras, e o som sai no mesmo bloco (ver o
  // teste "tocam igual ao processo").
  CHECK(iso->latencySamples() == local->latencySamples());

  const int blocks = 1500;  // 4 s a 128 quadros
  const Cost in = measure(*local, nullptr, cps, blocks);
  const Cost out = measure(*iso, process, cps, blocks);
  const double period = kBlock / kRate;
  const double wallExtra = (out.meanWall - in.meanWall) / period * 100.0;
  const double cpuExtra = (out.cpu - in.cpu) / period * 100.0;
  MESSAGE("bloco de 128 a 48 kHz (" << period * 1e3 << " ms): no processo " << in.meanWall * 1e6
                                    << " µs (máx " << in.maxWall * 1e6 << "), isolado "
                                    << out.meanWall * 1e6 << " µs (máx " << out.maxWall * 1e6
                                    << ")");
  MESSAGE("a mais por plugin isolado: " << wallExtra << "% do período em tempo de espera, "
                                        << cpuExtra << "% de CPU");
  CHECK(wallExtra < 3.0);
  CHECK(cpuExtra < 3.0);
  CHECK_FALSE(iso->crashed());
  iso.reset();
  CloseHandle(process);
}

namespace {

// Toca no ritmo do áudio um naar-hang isolado que trava no 100º bloco (e, se
// slowBlock > 0, atrasa 30 ms o bloco slowBlock) ao lado de um plugin no
// processo. Devolve o bloco do laço em que o plugin travou.
int playUntilHung(int slowBlock) {
  HANDLE process = nullptr;
  auto iso = isolatedWithProcess(vst3Description("naar-hang"), &process);
  iso->setParam(1, 0.1);  // trava no 100º bloco
  iso->setParam(2, slowBlock / 1000.0);
  auto other = loadTestPlugin("naar-params");  // outra trilha, no processo
  REQUIRE(other != nullptr);
  REQUIRE(iso->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  REQUIRE(other->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Block a;
  Block b;
  const double period = kBlock / kRate;
  const Pacer clock;  // só mede; o ritmo do laço começa depois do aquecimento
  // O plugin trava no 100º bloco que recebe, não no 100º que o NAAR toca: um
  // bloco que atrasa sai mudo e os seguintes nem vão ao plugin enquanto ele não
  // responde. Os que foram e não voltaram a tempo esperaram 2 blocos; os que
  // nem foram voltam na hora (meio caminho: 1,5 bloco).
  int sent = 0;
  int hangAt = -1;  // o bloco do laço que leva o plugin ao 100º
  auto runIsolated = [&](int n) {
    const double t = clock.now();
    b.run(*iso);
    const double took = clock.now() - t;
    if (maxAbs(b.out) != 0.0f || took > 1.5 * period) {
      ++sent;
      if (sent == 100 && hangAt < 0) {
        hangAt = n;
      }
    }
    return took;
  };
  // Como a sessão faz antes de pôr o plugin no grafo: 2 blocos de aquecimento.
  runIsolated(-1);
  runIsolated(-1);

  DWORD task = 0;
  HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
  const int total =
      static_cast<int>((1.5 + std::chrono::duration<double>(sandbox::kHangLimit).count()) / period);
  Pacer pacer;
  double worst = 0.0;
  float otherError = 0.0f;
  int firstSilent = -1;  // começo do silêncio que vai até o fim
  int crashedAt = -1;
  int silentBlocks = 0;
  for (int n = 0; n < total; ++n) {
    pacer.waitBlock(n);
    worst = std::max(worst, runIsolated(n));
    a.run(*other);
    otherError = std::max(otherError, maxDiff(a.out, a.in));
    if (maxAbs(b.out) == 0.0f) {
      ++silentBlocks;
      if (firstSilent < 0) {
        firstSilent = n;
      }
    } else {
      firstSilent = -1;
    }
    if (crashedAt < 0 && iso->crashed()) {
      crashedAt = n;
    }
  }
  if (mmcss != nullptr) {
    AvRevertMmThreadCharacteristics(mmcss);
  }
  const double crashDelay = (crashedAt - firstSilent) * period;
  MESSAGE("maior espera por bloco: " << worst * 1e3 << " ms (limite de 2 blocos: " << 2e3 * period
                                     << " ms); blocos mudos antes de travar: "
                                     << silentBlocks - (total - firstSilent) << "; travou no bloco "
                                     << hangAt << "; caído depois de " << crashDelay << " s");
  CHECK(worst < 2.0 * period + 0.004);
  CHECK(otherError == 0.0f);
  REQUIRE(hangAt >= 97);  // 2 de aquecimento + 98 no laço, no mínimo
  CHECK(firstSilent == hangAt);
  REQUIRE(crashedAt > firstSilent);
  CHECK(iso->crashCode() == plugins::kCrashHung);
  CHECK(crashDelay < std::chrono::duration<double>(sandbox::kHangLimit).count() + 0.1);
  iso->idle();  // encerra o processo travado
  CHECK(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0);
  CloseHandle(process);
  return hangAt;
}

}  // namespace

TEST_CASE("critério 2, tocando: plugin travado isolado não segura o bloco; o resto segue") {
  playUntilHung(0);
}

TEST_CASE("critério 2, tocando: blocos que não foram ao plugin não contam para a trava") {
  // O 50º bloco volta 30 ms depois: sai mudo, e os seguintes até ele voltar
  // nem chegam ao plugin, que então trava mais adiante no laço.
  CHECK(playUntilHung(50) > 97);
}

namespace {

void pumpSession(ui::Session& s, int blocks) {
  StereoBuffers out(kBlock);
  for (int i = 0; i < blocks; ++i) {
    s.engine().process(naar::platform::AudioInputBlock{}, out.ptrs, 2, kBlock);
    s.tick();
  }
}

// Toca até a condição valer (o disco precisa carregar antes de a trilha rodar).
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

const model::PluginSlot* findSlot(const ui::Session& s, model::Id track, model::Id slot) {
  const model::Track* t = s.project().findTrack(track);
  if (t == nullptr) {
    return nullptr;
  }
  for (const model::PluginSlot& p : t->inserts) {
    if (p.id == slot) {
      return &p;
    }
  }
  return nullptr;
}

}  // namespace

TEST_CASE(
    "sessão: \"Isolado\" por slot; a queda mostra \"plugin caiu\" e Recarregar volta com o estado "
    "salvo") {
  TempDir dir("sessao-isolado");
  {
    ui::Session s(dir.path(), nullptr, {}, [] { return true; }, {});
    std::set<std::string> blocked;
    s.setIsolation(plughostExe(), [&](const std::string& p) { return blocked.contains(p); });
    s.prepareAudio(kRate, kBlock, 0);
    // Uma trilha com áudio: trilha muda dorme e não chama o plugin.
    const auto wav = dir.path() / "fonte.wav";
    writeWavFloat(wav, noise(static_cast<std::size_t>(kRate) * 10, 5), static_cast<int>(kRate), 2);
    model::Id track = model::kNoId;
    std::string error;
    s.edit("trilha", [&](model::Transaction& tx) {
      track = model::edits::addTrack(tx, model::TrackKind::Audio, "T", 99);
      model::Clip c;
      c.media = s.importMedia(tx, wav, &error);
      c.length =
          naar::samplesToFlicks(static_cast<std::int64_t>(kRate) * 10, static_cast<int>(kRate));
      model::edits::addClip(tx, track, c);
    });
    REQUIRE_MESSAGE(error.empty(), error);
    const plugins::PluginDescription d = vst3Description("naar-crash");
    const model::Id slot = s.insertPlugin(track, 0, d, &error);
    REQUIRE_MESSAGE(slot != model::kNoId, error);
    CHECK_FALSE(s.slotSandboxed(slot));

    // O usuário marca "Isolado": abre no plughost com o estado de agora.
    s.instance(slot)->setParam(0, 0.3);
    pumpSession(s, 4);
    s.setSandboxed(track, slot, true);
    pumpSession(s, 4);
    REQUIRE(s.slotSandboxed(slot));
    REQUIRE(s.instance(slot)->editorInOwnWindow());
    CHECK(s.instance(slot)->paramValue(0) == doctest::Approx(0.3));
    CHECK(findSlot(s, track, slot)->sandboxed);

    // Estado salvo no projeto; depois o plugin cai tocando.
    s.captureStates();
    s.play();
    s.instance(slot)->setParam(1, 0.005);  // cai no 5º bloco
    REQUIRE(pumpUntil(s, [&] { return s.slotCrashed(slot); }, 5.0));
    MESSAGE(s.slotError(slot));
    CHECK(s.slotError(slot).starts_with("plugin caiu"));

    // Recarregar: isolado de novo, com o último estado salvo (ganho 0,3).
    s.reloadPlugin(slot);
    REQUIRE(pumpUntil(s, [&] { return !s.slotCrashed(slot); }, 5.0));
    pumpSession(s, 4);
    CHECK(s.slotError(slot).empty());
    REQUIRE(s.instance(slot) != nullptr);
    CHECK(s.slotSandboxed(slot));
    CHECK(s.instance(slot)->paramValue(0) == doctest::Approx(0.3));
    pumpSession(s, 20);
    CHECK_FALSE(s.slotCrashed(slot));
    s.stop();

    // Desfazer "Isolar" volta o plugin para o processo.
    while (findSlot(s, track, slot) != nullptr && findSlot(s, track, slot)->sandboxed) {
      REQUIRE(s.undo());
    }
    pumpSession(s, 4);
    REQUIRE(findSlot(s, track, slot) != nullptr);
    CHECK_FALSE(s.slotSandboxed(slot));
    CHECK_FALSE(s.instance(slot)->editorInOwnWindow());

    // Módulo na lista de bloqueio: entra isolado mesmo sem marcar.
    blocked.insert(d.path);
    const model::Id forced = s.insertPlugin(track, 1, d, &error);
    REQUIRE(forced != model::kNoId);
    CHECK(s.slotSandboxed(forced));
    CHECK(findSlot(s, track, forced)->sandboxed);
    s.shutdown();
  }
  CHECK(plughostChildren().empty());
}