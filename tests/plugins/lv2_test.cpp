// LV2 (etapa 9, D-108): o host lilv com o pacote de teste naar-lv2-test.lv2
// (tests/plugins/lv2). Varredura pelo naar-scan.exe, parâmetros e latência,
// mudança de parâmetro e nota na amostra certa, posição do transporte, estado
// (portas e state:interface), interface ui:WindowsUI, editor genérico,
// recursos que faltam, queda, isolamento no naar-plughost.exe e o instrumento
// tocando um clip MIDI pelo motor.

#include <doctest/doctest.h>
#include <imgui.h>

#include <windows.h>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "headless_gui.h"
#include "model/edits.h"
#include "model/project.h"
#include "platform/win/paths.h"
#include "plugins/lv2/lv2_instance.h"
#include "render_support.h"
#include "sandbox/sandboxed_instance.h"
#include "scanner/scanner.h"
#include "test_support.h"
#include "ui/generic_editor.h"

using namespace naar;
using namespace naartest;
namespace fs = std::filesystem;
using plugins::PluginDescription;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 128;

fs::path bundle() {
  return fs::path(NAAR_TEST_LV2_DIR) / L"naar-lv2-test.lv2";
}

// As descrições do pacote, sem criar os plugins (a lista toda do manifest).
PluginDescription describeOne(const char* uri) {
  std::vector<PluginDescription> list;
  std::string error;
  REQUIRE_MESSAGE(
      plugins::lv2::describeBundle(platform::toUtf8(bundle().wstring()), false, list, &error),
      error);
  for (const PluginDescription& d : list) {
    if (d.id == uri) {
      return d;
    }
  }
  FAIL("plugin LV2 de teste não encontrado: " << uri);
  return {};
}

std::unique_ptr<plugins::IPluginInstance> load(const char* uri) {
  std::string error;
  auto p = plugins::createPluginInstance(describeOne(uri), &error);
  REQUIRE_MESSAGE(p != nullptr, error);
  return p;
}

std::uint32_t paramId(const plugins::IPluginInstance& p, const char* name) {
  for (std::uint32_t i = 0; i < p.paramCount(); ++i) {
    if (p.paramInfo(i).name == name) {
      return p.paramInfo(i).id;
    }
  }
  FAIL("parâmetro não encontrado: " << name);
  return 0;
}

double plainOf(const plugins::IPluginInstance& p, const char* name) {
  const std::uint32_t id = paramId(p, name);
  return std::stod(p.paramText(id, p.paramValue(id)));
}

// Um bloco com entrada constante, eventos e mudanças de parâmetro.
struct Block {
  explicit Block(int frames = kBlock) : in(frames), out(frames) {
    std::fill(in.left.begin(), in.left.end(), 0.5f);
    std::fill(in.right.begin(), in.right.end(), 0.5f);
    events.data = eventStore.data();
    events.capacity = static_cast<std::uint32_t>(eventStore.size());
    params.data = paramStore.data();
    params.capacity = static_cast<std::uint32_t>(paramStore.size());
    transport.sampleRate = kRate;
  }
  void run(plugins::IPluginInstance& p) {
    const float* inputs[2] = {in.left.data(), in.right.data()};
    plugins::ProcessBlock b;
    b.inputs = inputs;
    b.numInputChannels = 2;
    b.outputs = out.ptrs;
    b.numOutputChannels = 2;
    b.numFrames = static_cast<int>(in.left.size());
    b.inEvents = &events;
    b.inParams = &params;
    b.transport = &transport;
    p.process(b);
    events.clear();
    params.clear();
  }
  void note(bool on, int offset, float velocity = 1.0f) {
    plugins::PluginEvent e;
    e.type = on ? plugins::PluginEvent::Type::NoteOn : plugins::PluginEvent::Type::NoteOff;
    e.data1 = 60;
    e.value = velocity;
    e.sampleOffset = offset;
    events.push(e);
  }
  StereoBuffers in;
  StereoBuffers out;
  std::vector<plugins::PluginEvent> eventStore = std::vector<plugins::PluginEvent>(32);
  std::vector<plugins::ParamChange> paramStore = std::vector<plugins::ParamChange>(32);
  plugins::EventBuffer events;
  plugins::ParamChangeBuffer params;
  plugins::TransportInfo transport;
};

// Janela de topo nunca mostrada: dona das interfaces dos plugins no teste.
struct HiddenParent {
  HiddenParent() {
    hwnd = CreateWindowExW(0, L"STATIC", L"naar-lv2-teste", WS_OVERLAPPEDWINDOW, 0, 0, 640, 480,
                           nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    REQUIRE(hwnd != nullptr);
  }
  ~HiddenParent() { DestroyWindow(hwnd); }
  HiddenParent(const HiddenParent&) = delete;
  HiddenParent& operator=(const HiddenParent&) = delete;
  HWND hwnd = nullptr;
};

std::wstring windowText(HWND h) {
  wchar_t text[128] = {};
  GetWindowTextW(h, text, 128);
  return text;
}

struct ResizeListener final : plugins::IPluginListener {
  void latencyChanged() override {}
  void parametersChanged() override {}
  void busesChanged() override {}
  void restartRequested() override {}
  void editorResizeRequested(plugins::EditorSize size) override { requested = size; }
  plugins::EditorSize requested;
};

}  // namespace

TEST_CASE("LV2 (etapa 9): varredura do pacote pelo naar-scan.exe") {
  const scanner::ScanResult r = scanner::scanOutOfProcess(
      scanExe(), bundle(), std::chrono::milliseconds(15000), plugins::PluginFormat::Lv2);
  REQUIRE_MESSAGE(r.status == scanner::ModuleStatus::Ok, r.reason);
  // O que exige urn:naar:test#impossible fica de fora; os outros três entram.
  REQUIRE(r.plugins.size() == 3);
  const PluginDescription* gain = nullptr;
  const PluginDescription* synth = nullptr;
  for (const PluginDescription& d : r.plugins) {
    CHECK(d.format == plugins::PluginFormat::Lv2);
    CHECK(d.id != "urn:naar:test:lv2-needy");
    CHECK(fs::path(platform::fromUtf8Path(d.path)) == bundle());
    if (d.id == "urn:naar:test:lv2-gain") {
      gain = &d;
    } else if (d.id == "urn:naar:test:lv2-synth") {
      synth = &d;
    }
  }
  REQUIRE(gain != nullptr);
  REQUIRE(synth != nullptr);
  CHECK(gain->name == "NAAR LV2 Ganho");
  CHECK(gain->vendor == "NAAR");
  CHECK(gain->version == "2.5");
  CHECK(gain->category == "Amplifier");
  CHECK_FALSE(gain->isInstrument);
  CHECK(gain->mainInputChannels == 2);
  CHECK(gain->mainOutputChannels == 2);
  CHECK(gain->hasEditor == 0);
  CHECK(synth->isInstrument);
  CHECK(synth->category == "Instrument");
  CHECK(synth->mainInputChannels == 0);
  CHECK(synth->hasEditor == 1);

  // Pelo Scanner: pacotes .lv2 nas pastas LV2; sem mudança, nada é varrido de novo.
  TempDir work("lv2-varredura");
  const fs::path folder = work.path() / L"LV2 é";
  fs::create_directories(folder);
  fs::copy(bundle(), folder / L"naar-lv2-test.lv2", fs::copy_options::recursive);
  fs::create_directories(folder / L"vazio.lv2");  // sem manifest.ttl: não é pacote
  CHECK(scanner::findLv2Bundles({folder}) == std::vector<fs::path>{folder / L"naar-lv2-test.lv2"});
  scanner::ScanConfig config;
  config.cacheFile = work.path() / L"plugins.json";
  config.scanExe = scanExe();
  config.lv2Folders = {folder};
  {
    scanner::Scanner scan(config);
    scan.scanNow(false);
    CHECK(scan.processesSpawned() == 1);
    const scanner::PluginCache cache = scan.snapshot();
    REQUIRE(cache.modules.size() == 1);
    CHECK(cache.modules[0].status == scanner::ModuleStatus::Ok);
    CHECK(cache.modules[0].format == plugins::PluginFormat::Lv2);
    CHECK(cache.modules[0].plugins.size() == 3);
  }
  scanner::Scanner again(config);
  REQUIRE(again.loadCache());
  again.scanNow(false);
  CHECK(again.processesSpawned() == 0);
}

TEST_CASE("LV2 (etapa 9): ganho, latência e parâmetro no meio do bloco na amostra certa") {
  auto p = load("urn:naar:test:lv2-gain");
  // A latência é porta do host, não parâmetro: sobram Inverter e Ganho.
  REQUIRE(p->paramCount() == 2);
  CHECK(p->paramInfo(0).name == "Inverter");
  CHECK(p->paramInfo(0).stepCount == 1);
  CHECK(p->paramInfo(1).name == "Ganho");
  CHECK(p->paramInfo(1).defaultValue == doctest::Approx(0.5));
  const std::uint32_t gain = paramId(*p, "Ganho");
  CHECK(p->paramText(gain, 0.25) == "0.5");
  CHECK(p->paramText(paramId(*p, "Inverter"), 1.0) == "Ligado");

  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->latencySamples() == 17);  // lida num run() de silêncio antes de tocar

  p->setParam(gain, 0.25);  // 0,5
  Block b;
  b.params.push({gain, 64, 1.0});  // 2,0 a partir da amostra 64
  b.run(*p);
  CHECK(b.out.left[0] == doctest::Approx(0.25));
  CHECK(b.out.left[63] == doctest::Approx(0.25));
  CHECK(b.out.left[64] == doctest::Approx(1.0));
  CHECK(b.out.right[127] == doctest::Approx(1.0));
  CHECK(p->paramValue(gain) == doctest::Approx(1.0));

  // Estado: as portas de controle vão e voltam.
  p->setParam(gain, 0.75);
  p->setParam(paramId(*p, "Inverter"), 1.0);
  b.run(*p);
  CHECK(b.out.left[0] == doctest::Approx(-0.75));
  const std::vector<std::uint8_t> state = p->saveState();
  REQUIRE(state.size() > 8);
  auto other = load("urn:naar:test:lv2-gain");
  REQUIRE(other->loadState(state));
  CHECK(other->paramValue(gain) == doctest::Approx(0.75));
  CHECK(other->paramValue(paramId(*other, "Inverter")) == doctest::Approx(1.0));
  CHECK_FALSE(other->loadState(std::vector<std::uint8_t>{1, 2, 3, 4, 5, 6, 7, 8, 9}));

  // Taxa nova: instância nova por dentro, o mesmo estado.
  REQUIRE(other->prepare(96000.0, 512, plugins::ProcessMode::Offline));
  Block big(512);
  big.run(*other);
  CHECK(big.out.left[511] == doctest::Approx(-0.75));
  CHECK(other->latencySamples() == 17);
  CHECK_FALSE(other->crashed());
}

TEST_CASE("LV2 (etapa 9): instrumento com MIDI e posição por átomos e estado próprio") {
  auto p = load("urn:naar:test:lv2-synth");
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  p->setParam(paramId(*p, "Nível"), 0.8);
  CHECK(p->paramInfo(1).readOnly);  // Notas

  Block b;
  b.transport.tempo = 133.0;
  b.transport.playing = true;
  b.note(true, 33, 1.0f);
  b.run(*p);
  CHECK(b.out.left[32] == 0.0f);
  CHECK(b.out.left[33] == doctest::Approx(0.8));
  CHECK(b.out.right[127] == doctest::Approx(0.8));
  CHECK(plainOf(*p, "Andamento") == doctest::Approx(133.0));
  b.transport.samplePosition += kBlock;
  b.note(false, 100);
  b.note(true, 120, 0.5f);  // fora de ordem no buffer: o host ordena
  b.note(false, 10);
  b.run(*p);
  CHECK(b.out.left[9] == doctest::Approx(0.8));
  CHECK(b.out.left[10] == 0.0f);
  CHECK(b.out.left[99] == 0.0f);
  CHECK(b.out.left[120] == doctest::Approx(0.8 * 64.0 / 127.0));  // velocidade 0,5 = 64
  CHECK(plainOf(*p, "Notas") == doctest::Approx(2.0));
  b.transport.samplePosition += kBlock;
  b.transport.tempo = 90.0;
  b.note(false, 0);
  b.note(true, 5);
  b.run(*p);
  CHECK(plainOf(*p, "Andamento") == doctest::Approx(90.0));
  CHECK(plainOf(*p, "Notas") == doctest::Approx(3.0));

  // O state:interface guarda a contagem; ela volta numa instância nova.
  const std::vector<std::uint8_t> state = p->saveState();
  auto other = load("urn:naar:test:lv2-synth");
  REQUIRE(other->loadState(state));
  CHECK(other->paramValue(paramId(*other, "Nível")) == doctest::Approx(0.8));
  REQUIRE(other->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Block c;
  c.run(*other);
  CHECK(plainOf(*other, "Notas") == doctest::Approx(3.0));
}

TEST_CASE("LV2 (etapa 9): interface ui:WindowsUI filha da janela do NAAR") {
  auto p = load("urn:naar:test:lv2-synth");
  ResizeListener listener;
  p->setListener(&listener);
  REQUIRE(p->hasEditor());
  HiddenParent parent;
  REQUIRE(p->openEditor(parent.hwnd, 1.0f));
  CHECK(p->editorOpen());
  HWND ui = FindWindowExW(parent.hwnd, nullptr, L"NaarLv2TestUi", nullptr);
  REQUIRE(ui != nullptr);
  CHECK(p->editorSize().width == 320);
  CHECK(p->editorSize().height == 200);
  CHECK(windowText(ui) == L"level=0.500");  // valores iniciais pelo port_event

  // Da interface para o plugin (write_function), marcando a última edição.
  const std::uint32_t level = paramId(*p, "Nível");
  SendMessageW(ui, WM_APP + 1, 250, 0);
  CHECK(p->paramValue(level) == doctest::Approx(0.25));
  CHECK((p->lastEdit() & 0xFFFFFFFFu) == level);

  // Do host para a interface no idle(), e o idle da própria interface.
  p->setParam(level, 0.8);
  p->idle();
  CHECK(windowText(ui) == L"level=0.800");
  CHECK(reinterpret_cast<std::intptr_t>(GetPropW(ui, L"naar-idles")) >= 1);

  // ui:resize: a interface aceita tamanho novo.
  CHECK(p->editorResizable());
  p->setEditorSize({400, 300});
  CHECK(p->editorSize().width == 400);
  CHECK(p->editorSize().height == 300);

  p->closeEditor();
  CHECK_FALSE(p->editorOpen());
  CHECK_FALSE(IsWindow(ui));
  // Abre de novo depois de fechar (a classe da janela foi registrada de novo).
  REQUIRE(p->openEditor(parent.hwnd, 1.0f));
  CHECK(FindWindowExW(parent.hwnd, nullptr, L"NaarLv2TestUi", nullptr) != nullptr);
  p->closeEditor();
  CHECK_FALSE(p->crashed());
}

TEST_CASE("LV2 (etapa 9): editor genérico para o plugin sem interface própria") {
  auto p = load("urn:naar:test:lv2-gain");
  REQUIRE_FALSE(p->hasEditor());
  const std::uint32_t gain = paramId(*p, "Ganho");
  const std::uint32_t invert = paramId(*p, "Inverter");

  HeadlessGui gui;
  ImVec2 first;
  ImVec2 sliderMin;
  ImVec2 sliderMax;
  float rowHeight = 0.0f;
  bool changed = false;
  gui.setDraw([&] {
    ImGui::Begin("genérico", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove);
    first = ImGui::GetCursorScreenPos();
    rowHeight = ImGui::GetFrameHeight();
    changed = ui::genericEditor(*p) || changed;
    sliderMin = ImGui::GetItemRectMin();  // o último controle: Ganho
    sliderMax = ImGui::GetItemRectMax();
    ImGui::End();
  });
  gui.frame();
  gui.frame();
  REQUIRE(sliderMax.x > sliderMin.x + 100.0f);

  // Arrasta o Ganho até a ponta direita: 1 (2,0).
  const float y = (sliderMin.y + sliderMax.y) / 2.0f;
  gui.drag(ImVec2(sliderMin.x + 20.0f, y), ImVec2(sliderMax.x + 40.0f, y));
  CHECK(changed);
  CHECK(p->paramValue(gain) == doctest::Approx(1.0));
  CHECK((p->lastEdit() & 0xFFFFFFFFu) == gain);

  // Botão direito: volta ao padrão (1,0).
  gui.move(sliderMin.x + 30.0f, y);
  gui.button(1, true);
  gui.button(1, false);
  CHECK(p->paramValue(gain) == doctest::Approx(0.5));

  // A caixa do Inverter (o primeiro controle).
  gui.move(first.x + rowHeight / 2.0f, first.y + rowHeight / 2.0f);
  gui.button(0, true);
  gui.button(0, false);
  CHECK(p->paramValue(invert) == doctest::Approx(1.0));

  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Block b;
  b.run(*p);
  CHECK(b.out.left[0] == doctest::Approx(-0.5));
}

TEST_CASE("LV2 (etapa 9): recurso que falta dá erro claro; a queda só marca o plugin") {
  std::string error;
  CHECK(plugins::createPluginInstance(describeOne("urn:naar:test:lv2-needy"), &error) == nullptr);
  CHECK(error.find("urn:naar:test#impossible") != std::string::npos);

  PluginDescription missing = describeOne("urn:naar:test:lv2-gain");
  missing.id = "urn:naar:test:nao-existe";
  CHECK(plugins::createPluginInstance(missing, &error) == nullptr);
  CHECK(error.find("urn:naar:test:nao-existe") != std::string::npos);

  auto p = load("urn:naar:test:lv2-crash");
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Block b;
  b.run(*p);
  CHECK(p->crashed());
  CHECK(p->crashCode() == 0xC0000005u);
  CHECK(b.out.left[0] == 0.0f);
  b.run(*p);  // não chama mais o plugin
  CHECK(b.out.left[64] == 0.0f);
}

TEST_CASE("LV2 (etapa 9): isolado no naar-plughost.exe, o mesmo som") {
  const PluginDescription d = describeOne("urn:naar:test:lv2-synth");
  std::string error;
  auto isolated = sandbox::createSandboxedInstance(d, fs::path(NAAR_PLUGHOST_EXE), &error);
  REQUIRE_MESSAGE(isolated != nullptr, error);
  CHECK(isolated->editorInOwnWindow());
  auto local = load("urn:naar:test:lv2-synth");
  std::vector<float> got[2];
  plugins::IPluginInstance* both[2] = {local.get(), isolated.get()};
  for (int i = 0; i < 2; ++i) {
    // Offline: o bloco isolado espera a resposta (ver sandbox_test.cpp).
    REQUIRE(both[i]->prepare(kRate, kBlock, plugins::ProcessMode::Offline));
    both[i]->setParam(paramId(*both[i], "Nível"), 0.6);
    Block b;
    for (int n = 0; n < 8; ++n) {
      if (n == 2) {
        b.note(true, 17, 0.75f);
      }
      if (n == 6) {
        b.note(false, 90);
      }
      b.run(*both[i]);
      got[i].insert(got[i].end(), b.out.left.begin(), b.out.left.end());
    }
  }
  REQUIRE(got[0].size() == got[1].size());
  CHECK(got[0][2 * kBlock + 16] == 0.0f);
  CHECK(got[0][2 * kBlock + 17] == doctest::Approx(0.6 * 95.0 / 127.0));
  CHECK(got[0] == got[1]);
  CHECK_FALSE(isolated->crashed());
}

TEST_CASE("LV2 (etapa 9): o instrumento toca um clip MIDI pelo motor") {
  using namespace naar::model;
  auto synth = load("urn:naar:test:lv2-synth");
  REQUIRE(synth->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Project project = makeEmptyProject();
  Id track = kNoId;
  Id slot = kNoId;
  {
    Transaction tx(project, "trilha");
    track = edits::addTrack(tx, TrackKind::Audio, "LV2", 0);
    PluginSlot s;
    s.format = "lv2";
    s.name = "NAAR LV2 Synth";
    slot = edits::insertPlugin(tx, track, 0, s);
    Clip c;
    c.kind = ClipKind::Midi;
    c.length = kFlicksPerSecond;
    const Id clip = edits::addClip(tx, track, c);
    MidiNote n;
    n.start = kFlicksPerSecond / 4;  // 0,25 s = amostra 12000
    n.length = kFlicksPerSecond / 4;
    n.key = 60;
    n.velocity = 127;
    edits::setNotes(tx, clip, {n});
  }
  RenderOptions o;
  o.block = kBlock;
  o.plugin = [&](Id id) { return id == slot ? synth.get() : nullptr; };
  const Stereo out = render(project, static_cast<std::size_t>(kRate) * 3 / 4, o);
  // Nível 0,5 × velocidade 1, da amostra da nota até a do fim (pan central).
  const float on = out.left[12000];
  CHECK(out.left[11999] == 0.0f);
  CHECK(on > 0.2f);
  CHECK(out.left[23999] == doctest::Approx(on));
  CHECK(out.left[24000] == 0.0f);
  CHECK(plainOf(*synth, "Notas") == doctest::Approx(1.0));
  CHECK(plainOf(*synth, "Andamento") == doctest::Approx(120.0));
}
