// Host CLAP com os plugins de teste do repositório (seção 15): os mesmos
// critérios do host VST3 (host_test.cpp).

#include <doctest/doctest.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <vector>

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

void pumpMessages(plugins::IPluginInstance& p, int rounds) {
  MSG msg;
  for (int i = 0; i < rounds; ++i) {
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    p.idle();
    Sleep(10);
  }
}

}  // namespace

TEST_CASE("clap: naar-params carrega e descreve barramentos, parâmetros e editor") {
  const plugins::PluginDescription d = testClapDescription("naar-params");
  CHECK(d.format == plugins::PluginFormat::Clap);
  CHECK(d.id == "org.naar.test.naar-params");
  CHECK(d.vendor == "NAAR testes");
  CHECK(d.isInstrument);
  CHECK(d.hasEditor == 1);
  CHECK(d.mainOutputChannels == 2);
  auto p = loadTestClap("naar-params");
  REQUIRE(p != nullptr);
  CHECK(p->paramCount() == 1000);
  CHECK(p->paramInfo(0).name == "Ganho");
  CHECK(p->paramInfo(1).name == "Tom");
  CHECK(p->paramInfo(999).id == 999);
  CHECK(p->paramInfo(1).defaultValue == doctest::Approx(0.5));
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
    "clap: 10 s de processamento sem alocar nem travar, eco de parâmetro no deslocamento exato") {
  auto p = loadTestClap("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));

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

TEST_CASE("clap: setParam chega ao processador, com e sem o plugin ativado") {
  auto p = loadTestClap("naar-params");
  REQUIRE(p != nullptr);
  // Desativado: o valor vai por params.flush() na thread da interface.
  p->setParam(0, 0.5);
  CHECK(p->paramValue(0) == doctest::Approx(0.5));
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(0.5f));
  p->setParam(0, 0.25);
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(0.25f));
  CHECK(p->paramValue(0) == doctest::Approx(0.25));
  CHECK(p->paramText(0, 0.25) == "0.250");
  CHECK((p->lastEdit() & 0xFFFFFFFFu) == 0);
}

TEST_CASE("clap: faixa real do parâmetro convertida de e para 0..1") {
  auto p = loadTestClap("naar-crash");
  REQUIRE(p != nullptr);
  // "Blocos até falhar": 0..1000 no plugin, degraus de 1.
  CHECK(p->paramInfo(1).stepCount == 1000);
  CHECK(p->paramInfo(1).defaultValue == doctest::Approx(0.1));
  CHECK(p->paramValue(1) == doctest::Approx(0.1));
  CHECK(p->paramText(1, 0.25) == "250");
  p->setParam(1, 0.0504);  // 50,4 blocos: o plugin recebe 50
  CHECK(p->paramValue(1) == doctest::Approx(0.05));
}

TEST_CASE("clap: estado salvo e restaurado em outra instância") {
  std::vector<std::uint8_t> state;
  {
    auto p = loadTestClap("naar-params");
    REQUIRE(p != nullptr);
    REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
    p->setParam(0, 0.4);
    p->setParam(500, 0.9);
    processConstant(*p, 1.0f);
    state = p->saveState();
    REQUIRE(state.size() > 16);
  }
  auto q = loadTestClap("naar-params");
  REQUIRE(q != nullptr);
  REQUIRE(q->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(q->paramValue(0) == doctest::Approx(1.0));
  REQUIRE(q->loadState(state));
  CHECK(q->paramValue(0) == doctest::Approx(0.4));
  CHECK(q->paramValue(500) == doctest::Approx(0.9));
  CHECK(processConstant(*q, 1.0f)[10] == doctest::Approx(0.4f));
  const std::vector<std::uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
  CHECK_FALSE(q->loadState(junk));
  CHECK_FALSE(q->crashed());
}

TEST_CASE(
    "clap: editor embutido muda o som, pede tamanho, respeita limites e usa o timer do host") {
  auto p = loadTestClap("naar-params");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  Listener listener;
  ui::PluginEditorWindow window;
  listener.window = &window;
  p->setListener(&listener);
  REQUIRE(window.open(nullptr, p.get(), "naar-params CLAP (teste)", {}));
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

  HWND editor = FindWindowExW(window.hwnd(), nullptr, L"NaarTestClapEditor", nullptr);
  REQUIRE(editor != nullptr);
  CHECK(IsWindowVisible(editor));

  RECT rc;
  GetClientRect(editor, &rc);
  const LPARAM at = MAKELPARAM(rc.right / 4, 5);
  SendMessageW(editor, WM_LBUTTONDOWN, MK_LBUTTON, at);
  SendMessageW(editor, WM_LBUTTONUP, 0, at);
  CHECK(p->paramValue(0) == doctest::Approx(0.25).epsilon(0.01));
  // A edição vai ao processador como evento de saída e conta para "aprender".
  CHECK(processConstant(*p, 1.0f)[10] == doctest::Approx(0.25f).epsilon(0.01));
  CHECK((p->lastEdit() & 0xFFFFFFFFu) == 0);
  CHECK((p->lastEdit() >> 32) >= 1);

  SendMessageW(editor, WM_RBUTTONUP, 0, 0);
  CHECK(listener.resizes == 1);
  CHECK(clientSize().width == initial.width + 50);
  CHECK(clientSize().height == initial.height + 20);
  CHECK(p->editorSize().width == initial.width + 50);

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

  SetWindowPos(window.hwnd(), nullptr, 0, 0, 700, 400, SWP_NOMOVE | SWP_NOZORDER);
  CHECK(p->editorSize().width == clientSize().width);
  CHECK(p->editorSize().height == clientSize().height);

  // O timer do editor (timer-support do host) roda na thread da interface.
  pumpMessages(*p, 10);
  CHECK_FALSE(p->crashed());

  window.close();
  CHECK_FALSE(p->editorOpen());
  p->setListener(nullptr);
}

TEST_CASE("clap: naar-crash cai no process, fica marcado e o processo continua") {
  auto p = loadTestClap("naar-crash");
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
  const std::vector<float> after = processConstant(*p, 0.5f);
  CHECK(std::all_of(after.begin(), after.end(), [](float s) { return s == 0.0f; }));
  CHECK(p->saveState().empty());
  CHECK_FALSE(p->idle());
  p.reset();
}

TEST_CASE("clap: naar-latency informa a latência, atrasa o sinal e pede reinício ao mudar") {
  auto p = loadTestClap("naar-latency");
  REQUIRE(p != nullptr);
  Listener listener;
  p->setListener(&listener);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->latencySamples() == 1000);
  CHECK(impulseDelay(*p, 8) == 1000);

  p->setParam(1, 0.0128);  // 128 amostras
  processConstant(*p, 0.0f);
  CHECK(p->idle());
  CHECK(listener.latency == 1);        // request_restart vira um novo prepare
  CHECK(p->latencySamples() == 1000);  // só muda na próxima ativação
  p->release();
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(p->latencySamples() == 128);
  CHECK(impulseDelay(*p, 2) == 128);
  p->setListener(nullptr);
}

TEST_CASE("clap: naar-nan emite NaN quando pedido e o host não cai") {
  auto p = loadTestClap("naar-nan");
  REQUIRE(p != nullptr);
  REQUIRE(p->prepare(kRate, kBlock, plugins::ProcessMode::Realtime));
  CHECK(std::isfinite(processConstant(*p, 0.5f)[0]));
  p->setParam(1, 1.0);
  CHECK(std::isnan(processConstant(*p, 0.5f)[0]));
  CHECK_FALSE(p->crashed());
}
