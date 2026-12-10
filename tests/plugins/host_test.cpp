// Host VST3 com os plugins de teste (seção 15).

#include <doctest/doctest.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include "audio/test_track_engine.h"
#include "core/rt_check.h"
#include "plugins/plugin_instance.h"
#include "test_support.h"
#include "ui/plugin_editor_window.h"

using namespace naar;
using namespace naartest;
using plugins::PluginEvent;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

struct Listener final : plugins::IPluginListener {
  void latencyChanged() override { ++latency; }
  void parametersChanged() override { ++parameters; }
  void busesChanged() override { ++buses; }
  void restartRequested() override { ++restart; }
  void editorResizeRequested(plugins::EditorSize size) override {
    ++resizes;
    if (window != nullptr) {
      window->resizeToEditor(size);
    }
  }
  int latency = 0;
  int parameters = 0;
  int buses = 0;
  int restart = 0;
  int resizes = 0;
  ui::PluginEditorWindow* window = nullptr;
};

// Processa um bloco com entrada constante e devolve a saída esquerda.
std::vector<float> processConstant(plugins::IPluginInstance& p, float input, int frames = kBlock) {
  StereoBuffers in(frames);
  StereoBuffers out(frames);
  std::fill(in.left.begin(), in.left.end(), input);
  std::fill(in.right.begin(), in.right.end(), input);
  plugins::ProcessBlock block;
  block.inputs = in.ptrs;
  block.numInputChannels = 2;
  block.outputs = out.ptrs;
  block.numOutputChannels = 2;
  block.numFrames = frames;
  p.process(block);
  return out.left;
}

// Impulso na amostra 0 e devolve a posição do primeiro valor diferente de zero.
int impulseDelay(plugins::IPluginInstance& p, int maxBlocks) {
  for (int b = 0; b < maxBlocks; ++b) {
    StereoBuffers in(kBlock);
    StereoBuffers out(kBlock);
    if (b == 0) {
      in.left[0] = 1.0f;
      in.right[0] = 1.0f;
    }
    plugins::ProcessBlock block;
    block.inputs = in.ptrs;
    block.numInputChannels = 2;
    block.outputs = out.ptrs;
    block.numOutputChannels = 2;
    block.numFrames = kBlock;
    p.process(block);
    for (int i = 0; i < kBlock; ++i) {
      if (out.left[static_cast<std::size_t>(i)] != 0.0f) {
        return b * kBlock + i;
      }
    }
  }
  return -1;
}

}  // namespace

TEST_CASE("vst3: naar-params carrega e descreve barramentos, parâmetros e editor") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  CHECK(p->description().name == "naar-params");
  CHECK(p->description().isInstrument);
  CHECK(p->paramCount() == 1000);
  CHECK(p->paramInfo(0).name == "Ganho");
  CHECK(p->paramInfo(1).name == "Tom");
  CHECK(p->paramInfo(999).id == 999);
  CHECK(p->hasEditor());
  const plugins::BusLayout layout = p->busLayout();
  REQUIRE(layout.inputs.size() == 1);
  REQUIRE(layout.outputs.size() == 1);
  CHECK(layout.outputs[0].channels == 2);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->isPrepared());
  CHECK(p->latencySamples() == 0);
  p->release();
  CHECK_FALSE(p->isPrepared());
}

TEST_CASE(
    "vst3: 10 s de processamento sem alocar nem travar, eco de parâmetro no deslocamento exato") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));

  // Tudo alocado antes do escopo de tempo real.
  StereoBuffers in(kBlock);
  StereoBuffers out(kBlock);
  std::vector<plugins::ParamChange> paramStorage(8);
  std::vector<PluginEvent> inStorage(16);
  std::vector<PluginEvent> outStorage(64);
  plugins::ParamChangeBuffer params{paramStorage.data(), 0, 8};
  plugins::EventBuffer inEvents{inStorage.data(), 0, 16};
  plugins::EventBuffer outEvents{outStorage.data(), 0, 64};
  plugins::TransportInfo transport;
  transport.playing = true;

  const int blocks = static_cast<int>(10.0 * kRate / kBlock);
  int echoes = 0;
  int wrongEchoes = 0;
  float peak = 0.0f;
  const std::uint64_t violationsBefore = realtimeViolations();
  {
    const rt::ScopedRealtimeThread realtime;
    for (int b = 0; b < blocks; ++b) {
      params.clear();
      inEvents.clear();
      outEvents.clear();
      // Parâmetro 300 (canal 2, CC 44) em deslocamento variável.
      const std::int32_t offset = (b * 37) % kBlock;
      const double value = (b % 128) / 127.0;
      params.push({300, offset, value});
      if (b % 50 == 0) {
        inEvents.push({PluginEvent::Type::NoteOn, 0, 60, 5, 0.8f, -1});
      } else if (b % 50 == 25) {
        inEvents.push({PluginEvent::Type::NoteOff, 0, 60, 5, 0.0f, -1});
      }
      plugins::ProcessBlock block;
      block.inputs = in.ptrs;
      block.numInputChannels = 2;
      block.outputs = out.ptrs;
      block.numOutputChannels = 2;
      block.numFrames = kBlock;
      block.inEvents = &inEvents;
      block.outEvents = &outEvents;
      block.inParams = &params;
      block.transport = &transport;
      p->process(block);
      transport.samplePosition += kBlock;
      for (std::uint32_t i = 0; i < outEvents.count; ++i) {
        const PluginEvent& e = outEvents.data[i];
        if (e.type != PluginEvent::Type::ControlChange) {
          continue;
        }
        ++echoes;
        const bool exact = e.channel == 2 && e.data1 == 44 && e.sampleOffset == offset &&
                           std::fabs(e.value - static_cast<float>(value)) < 0.5f / 127.0f;
        wrongEchoes += exact ? 0 : 1;
      }
      for (const float s : out.left) {
        peak = std::max(peak, std::fabs(s));
      }
    }
  }
  CHECK(realtimeViolations() == violationsBefore);
  CHECK(echoes == blocks);
  CHECK(wrongEchoes == 0);
  CHECK(peak > 0.01f);  // as notas tocaram
  CHECK_FALSE(p->crashed());
}

TEST_CASE("vst3: setParam chega ao processador e idle() aplica os parâmetros de saída") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(1.0f));
  p->setParam(0, 0.25);
  CHECK(p->paramValue(0) == doctest::Approx(0.25));
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(0.25f));
  CHECK(p->paramText(0, 0.25).size() > 0);
}

TEST_CASE("vst3: estado salvo e restaurado em outra instância") {
  std::vector<std::uint8_t> state;
  {
    auto p = loadTestPlugin("naar-params");
    REQUIRE(p != nullptr);
    REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
    p->setParam(0, 0.4);
    p->setParam(500, 0.9);
    processConstant(*p, 1.0f);  // o processador recebe os valores
    state = p->saveState();
    REQUIRE(state.size() > 16);
  }
  auto q = loadTestPlugin("naar-params");
  REQUIRE(q != nullptr);
  REQUIRE(q->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(q->paramValue(0) == doctest::Approx(1.0));
  REQUIRE(q->loadState(state));
  CHECK(q->paramValue(0) == doctest::Approx(0.4));
  CHECK(q->paramValue(500) == doctest::Approx(0.9));
  CHECK(processConstant(*q, 1.0f)[10] == doctest::Approx(0.4f));
  // Estado de outro formato é recusado sem cair.
  const std::vector<std::uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8, 9};
  CHECK_FALSE(q->loadState(junk));
  CHECK_FALSE(q->crashed());
}

TEST_CASE("vst3: editor em janela própria muda o som, pede tamanho e respeita limites") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Listener listener;
  ui::PluginEditorWindow window;
  listener.window = &window;
  p->setListener(&listener);
  REQUIRE(window.open(nullptr, p.get(), "naar-params (teste)", {}));
  REQUIRE(p->editorOpen());
  CHECK(p->editorResizable());

  auto clientSize = [&] {
    RECT rc;
    GetClientRect(window.hwnd(), &rc);
    return plugins::EditorSize{rc.right, rc.bottom};
  };
  const plugins::EditorSize initial = p->editorSize();
  CHECK(initial.width > 0);
  CHECK(clientSize().width == initial.width);
  CHECK(clientSize().height == initial.height);

  HWND editor = FindWindowExW(window.hwnd(), nullptr, L"NaarTestPluginEditor", nullptr);
  REQUIRE(editor != nullptr);

  // Arrastar na barra de cima a 25% da largura muda o ganho para 0,25.
  RECT rc;
  GetClientRect(editor, &rc);
  const LPARAM at = MAKELPARAM(rc.right / 4, 5);
  SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at);
  SendMessageW(editor, WM_LBUTTONUP, 0, at);
  CHECK(p->paramValue(0) == doctest::Approx(0.25).epsilon(0.01));
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(0.25f).epsilon(0.01));

  // Clique direito: o editor pede +50 x +20 (IPlugFrame::resizeView).
  SendMessageW(editor, WM_RBUTTONUP, 0, 0);
  CHECK(listener.resizes == 1);
  CHECK(clientSize().width == initial.width + 50);
  CHECK(clientSize().height == initial.height + 20);
  CHECK(p->editorSize().width == initial.width + 50);

  // Arrastar a borda para menos que o mínimo do editor: o retângulo é ajustado.
  RECT drag;
  GetWindowRect(window.hwnd(), &drag);
  drag.right = drag.left + 50;
  drag.bottom = drag.top + 40;
  SendMessageW(window.hwnd(), WM_SIZING, WMSZ_BOTTOMRIGHT, reinterpret_cast<LPARAM>(&drag));
  RECT frame{0, 0, 0, 0};
  AdjustWindowRectExForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(window.hwnd(), GWL_STYLE)),
                           FALSE, 0, GetDpiForWindow(window.hwnd()));
  const plugins::EditorSize minimum = p->constrainEditorSize({1, 1});
  CHECK((drag.right - drag.left) - (frame.right - frame.left) == minimum.width);
  CHECK((drag.bottom - drag.top) - (frame.bottom - frame.top) == minimum.height);

  // O usuário redimensiona: o editor recebe o tamanho novo.
  SetWindowPos(window.hwnd(), nullptr, 0, 0, 700, 400, SWP_NOMOVE | SWP_NOZORDER);
  CHECK(p->editorSize().width == clientSize().width);
  CHECK(p->editorSize().height == clientSize().height);

  window.close();
  CHECK_FALSE(p->editorOpen());
  p->setListener(nullptr);
}

TEST_CASE("vst3: naar-crash cai no process, fica marcado e o processo continua") {
  auto p = loadTestPlugin("naar-crash");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  p->setParam(1, 0.003);  // cai no 3º bloco
  CHECK(processConstant(*p, 0.5f)[0] == doctest::Approx(0.5f));
  CHECK(processConstant(*p, 0.5f)[0] == doctest::Approx(0.5f));
  CHECK_FALSE(p->crashed());
  const std::vector<float> out = processConstant(*p, 0.5f);
  CHECK(p->crashed());
  CHECK(p->crashCode() == 0xC0000005u);
  CHECK(std::all_of(out.begin(), out.end(), [](float s) { return s == 0.0f; }));
  // Depois de cair o plugin não é mais chamado: silêncio e valores padrão.
  const std::vector<float> after = processConstant(*p, 0.5f);
  CHECK(std::all_of(after.begin(), after.end(), [](float s) { return s == 0.0f; }));
  CHECK(p->saveState().empty());
  CHECK_FALSE(p->idle());
  // Destruir a instância não chama o plugin (fica em quarentena).
  p.reset();
}

TEST_CASE("vst3: naar-latency informa a latência e atrasa o sinal nessa medida") {
  auto p = loadTestPlugin("naar-latency");
  REQUIRE(p != nullptr);
  Listener listener;
  p->setListener(&listener);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->latencySamples() == 1000);
  CHECK(impulseDelay(*p, 8) == 1000);

  p->setParam(1, 0.0128);  // 128 amostras
  processConstant(*p, 0.0f);
  CHECK(p->idle());
  CHECK(listener.latency == 1);  // restartComponent(kLatencyChanged)
  p->release();
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->latencySamples() == 128);
  CHECK(impulseDelay(*p, 2) == 128);
  p->setListener(nullptr);
}

TEST_CASE("trilha de teste: sintetizador interno toca sem plugin") {
  audio::TestTrackEngine engine;
  engine.prepare(kRate, kBlock);
  StereoBuffers out(kBlock);
  engine.noteOn(69, 1.0f);
  for (int i = 0; i < 20; ++i) {
    engine.process(out.ptrs, 2, kBlock);
  }
  const auto peaks = engine.takePeaks();
  CHECK(peaks.peakLeft > 0.05f);
  CHECK(peaks.peakRight == doctest::Approx(peaks.peakLeft));
}

TEST_CASE("trilha de teste: NaN do plugin vira silêncio e aviso") {
  auto p = loadTestPlugin("naar-nan");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  audio::TestTrackEngine engine;
  engine.prepare(kRate, kBlock);
  engine.setPlugin(p.get());
  engine.noteOn(60, 1.0f);
  StereoBuffers out(kBlock);
  for (int i = 0; i < 5; ++i) {
    engine.process(out.ptrs, 2, kBlock);
  }
  CHECK(engine.nonFiniteBlocks() == 0);
  p->setParam(1, 1.0);
  engine.process(out.ptrs, 2, kBlock);
  CHECK(engine.nonFiniteBlocks() >= 1);
  CHECK(std::all_of(out.left.begin(), out.left.end(), [](float s) { return s == 0.0f; }));
  CHECK(engine.detachPlugin());
  CHECK(engine.takeRetired() == p.get());
  CHECK(engine.takeRetired() == nullptr);
}

TEST_CASE("trilha de teste: troca de plugin com a thread de áudio rodando e depois de ela morrer") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  audio::TestTrackEngine engine;
  engine.prepare(kRate, kBlock);

  // Uma thread faz o papel do dispositivo: audioStarting, blocos, audioStopped.
  std::atomic<bool> stop{false};
  std::atomic<int> blocks{0};
  auto device = [&] {
    StereoBuffers out(kBlock);
    engine.audioStarting({});
    while (!stop.load()) {
      engine.process(out.ptrs, 2, kBlock);
      blocks.fetch_add(1);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    engine.audioStopped();
  };

  engine.setStreaming(true);
  std::thread audio(device);
  engine.setPlugin(p.get());  // logo depois do start: só a thread de áudio consome
  while (blocks.load() < 20) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(engine.detachPlugin());
  CHECK(engine.takeRetired() == p.get());

  // O dispositivo morre sozinho (sem stop() da interface) com o plugin dentro.
  engine.setPlugin(p.get());
  while (blocks.load() < 40) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  stop.store(true);
  audio.join();
  CHECK(engine.detachPlugin());  // não espera 2 s: a interface assume a fila
  CHECK(engine.takeRetired() == p.get());
  engine.setStreaming(false);
}

TEST_CASE("trilha de teste: instrumento com notas do teclado, sem alocar na thread de áudio") {
  auto p = loadTestPlugin("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  audio::TestTrackEngine engine;
  engine.prepare(kRate, kBlock);
  engine.setPlugin(p.get());
  StereoBuffers out(kBlock);
  const std::uint64_t before = realtimeViolations();
  float peak = 0.0f;
  for (int b = 0; b < 400; ++b) {
    if (b % 40 == 0) {
      engine.noteOn(60 + (b / 40), 0.9f);
    } else if (b % 40 == 20) {
      engine.noteOff(60 + (b / 40));
    }
    {
      const rt::ScopedRealtimeThread realtime;
      engine.process(out.ptrs, 2, kBlock);
    }
    peak = std::max(peak, engine.takePeaks().peakLeft);
  }
  CHECK(realtimeViolations() == before);
  CHECK(peak > 0.05f);
  engine.allNotesOff();
  CHECK(engine.detachPlugin());
}
