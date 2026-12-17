// Plugins de terceiros da seção 15 (critério 1 das etapas 1 e 4), sem ninguém
// na frente da tela. Só roda com a lista de módulos na variável de ambiente:
//
//   $env:NAAR_THIRD_PARTY_VST3 = "C:\...\Surge XT.vst3;C:\...\Odin2.vst3"
//   $env:NAAR_THIRD_PARTY_CLAP = "C:\...\Surge XT.clap;C:\...\Odin2.clap"
//   naar_plugin_tests.exe -tc="terceiros*"
//
// Para cada classe de áudio de cada pacote: carrega, abre e fecha o editor em
// janela própria três vezes, processa 2 s (notas nos instrumentos, ruído nos
// efeitos) sem cair e sem NaN, muda um parâmetro e confere que o estado salvo
// leva a mudança para outra instância. Ouvir o som mudar pelo editor continua
// no roteiro manual (docs/ROTEIRO_MANUAL.md).
//
// O caso "isolados" faz o mesmo com cada plugin em naar-plughost.exe, com o
// editor na janela do plughost.

#include <doctest/doctest.h>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include <tlhelp32.h>

#include "platform/win/paths.h"
#include "plugins/plugin_instance.h"
#include "plugins/clap/clap_instance.h"
#include "plugins/vst3/vst3_instance.h"
#include "sandbox/sandboxed_instance.h"
#include "test_support.h"
#include "ui/plugin_editor_window.h"

using namespace naar;
using namespace naartest;
using plugins::PluginEvent;

namespace {

constexpr double kRate = 48000.0;
constexpr int kBlock = 256;

std::vector<std::wstring> bundlesFromEnvironment(const wchar_t* variable) {
  std::vector<std::wstring> out;
  wchar_t* value = nullptr;
  std::size_t len = 0;
  if (_wdupenv_s(&value, &len, variable) != 0 || value == nullptr) {
    return out;
  }
  std::wstring list(value);
  std::free(value);  // NOLINT(cppcoreguidelines-no-malloc)
  std::size_t start = 0;
  while (start <= list.size()) {
    const std::size_t end = std::min(list.find(L';', start), list.size());
    if (end > start) {
      out.push_back(list.substr(start, end - start));
    }
    start = end + 1;
  }
  return out;
}

// 2 s de áudio: notas a cada meio segundo nos instrumentos, ruído nos efeitos.
// Devolve o pico; -1 se apareceu NaN ou infinito.
float play(plugins::IPluginInstance& p, bool instrument) {
  StereoBuffers in(kBlock);
  StereoBuffers out(kBlock);
  std::vector<PluginEvent> storage(16);
  plugins::EventBuffer events{storage.data(), 0, 16};
  plugins::TransportInfo transport;
  transport.sampleRate = kRate;
  transport.playing = true;
  std::uint32_t noise = 12345;
  float peak = 0.0f;
  const int blocks = static_cast<int>(2.0 * kRate / kBlock);
  for (int b = 0; b < blocks; ++b) {
    events.clear();
    if (instrument && b % 94 == 0) {
      events.push({PluginEvent::Type::NoteOn, 0, static_cast<std::uint8_t>(60 + (b / 94) % 12), 0,
                   0.8f, -1});
    } else if (instrument && b % 94 == 60) {
      events.push({PluginEvent::Type::NoteOff, 0, static_cast<std::uint8_t>(60 + (b / 94) % 12), 0,
                   0.0f, -1});
    }
    for (int i = 0; i < kBlock; ++i) {
      noise ^= noise << 13;
      noise ^= noise >> 17;
      noise ^= noise << 5;
      const float s = instrument ? 0.0f : (static_cast<float>(noise) / 4294967296.0f - 0.5f) * 0.4f;
      in.left[static_cast<std::size_t>(i)] = s;
      in.right[static_cast<std::size_t>(i)] = s;
    }
    plugins::ProcessBlock block;
    block.inputs = in.ptrs;
    block.numInputChannels = 2;
    block.outputs = out.ptrs;
    block.numOutputChannels = 2;
    block.numFrames = kBlock;
    block.inEvents = &events;
    block.transport = &transport;
    p.process(block);
    transport.samplePosition += kBlock;
    for (int i = 0; i < kBlock; ++i) {
      const float l = out.left[static_cast<std::size_t>(i)];
      const float r = out.right[static_cast<std::size_t>(i)];
      if (!std::isfinite(l) || !std::isfinite(r)) {
        return -1.0f;
      }
      peak = std::max({peak, std::fabs(l), std::fabs(r)});
    }
  }
  return peak;
}

// Primeiro parâmetro contínuo que o usuário pode mexer.
bool pickParam(plugins::IPluginInstance& p, plugins::ParamInfo* out) {
  for (std::uint32_t i = 0; i < p.paramCount(); ++i) {
    const plugins::ParamInfo info = p.paramInfo(i);
    if (info.automatable && !info.readOnly && !info.isBypass && info.stepCount == 0) {
      *out = info;
      return true;
    }
  }
  return false;
}

std::unique_ptr<plugins::IPluginInstance> create(const plugins::PluginDescription& d,
                                                 bool isolated) {
  std::string error;
  auto p = isolated ? sandbox::createSandboxedInstance(d, NAAR_PLUGHOST_EXE, &error)
                    : plugins::createPluginInstance(d, &error);
  if (p == nullptr) {
    FAIL_CHECK(d.name << ": " << error);
  }
  return p;
}

// Leva para fora da tela as janelas visíveis dos plughosts deste processo.
void moveIsolatedEditorsAway() {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) {
    return;
  }
  std::vector<DWORD> pids;
  PROCESSENTRY32W e{};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
    if (e.th32ParentProcessID == GetCurrentProcessId()) {
      pids.push_back(e.th32ProcessID);
    }
  }
  CloseHandle(snap);
  EnumWindows(
      [](HWND w, LPARAM lp) -> BOOL {
        const auto* list = reinterpret_cast<const std::vector<DWORD>*>(lp);  // NOLINT
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (IsWindowVisible(w) && std::find(list->begin(), list->end(), pid) != list->end()) {
          SetWindowPos(w, nullptr, -32000, -32000, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&pids));  // NOLINT
}

void checkThirdParty(plugins::PluginFormat format, bool isolated) {
  const bool clap = format == plugins::PluginFormat::Clap;
  const wchar_t* variable = clap ? L"NAAR_THIRD_PARTY_CLAP" : L"NAAR_THIRD_PARTY_VST3";
  const std::vector<std::wstring> bundles = bundlesFromEnvironment(variable);
  if (bundles.empty()) {
    MESSAGE(platform::toUtf8(variable) << " não definida; plugins de terceiros não testados");
    return;
  }
  for (const std::wstring& bundle : bundles) {
    const std::string path = platform::toUtf8(bundle);
    std::vector<plugins::PluginDescription> list;
    std::string error;
    CAPTURE(path);
    const bool described = clap ? plugins::clap::describeModule(path, true, list, &error)
                                : plugins::vst3::describeModule(path, true, list, &error);
    REQUIRE_MESSAGE(described, error);
    REQUIRE_FALSE(list.empty());
    for (const plugins::PluginDescription& d : list) {
      CAPTURE(d.name);
      auto p = create(d, isolated);
      REQUIRE(p != nullptr);
      // Isolado, cada bloco espera o plughost inteiro: o teste não depende de
      // a máquina estar livre.
      const plugins::ProcessMode mode =
          isolated ? plugins::ProcessMode::Offline : plugins::ProcessMode::Realtime;
      REQUIRE(p->prepare(kRate, kBlock, mode));

      // Isolado: a janela é do plughost.
      if (isolated && p->hasEditor()) {
        for (int round = 0; round < 3; ++round) {
          REQUIRE(p->openEditor(nullptr, 1.0f));
          moveIsolatedEditorsAway();
          for (int i = 0; i < 20; ++i) {
            p->idle();
            Sleep(10);
          }
          CHECK(p->editorOpen());
          p->closeEditor();
          CHECK_FALSE(p->editorOpen());
        }
      }

      // Editor em janela própria, fora da tela, três vezes seguidas.
      if (!isolated && p->hasEditor()) {
        for (int round = 0; round < 3; ++round) {
          ui::PluginEditorWindow window;
          REQUIRE(window.open(nullptr, p.get(), d.name + " (teste)", {}));
          SetWindowPos(window.hwnd(), nullptr, -32000, -32000, 0, 0,
                       SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
          CHECK(p->editorOpen());
          const plugins::EditorSize size = p->editorSize();
          CHECK(size.width > 100);
          CHECK(size.height > 100);
          MSG msg;
          for (int i = 0; i < 20; ++i) {  // o editor desenha e responde
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
              TranslateMessage(&msg);
              DispatchMessageW(&msg);
            }
            p->idle();
            Sleep(10);
          }
          window.close();
          CHECK_FALSE(p->editorOpen());
        }
      }

      const float peak = play(*p, d.isInstrument);
      CHECK(peak >= 0.0f);  // sem NaN nem infinito
      if (d.isInstrument) {
        CHECK(peak > 0.001f);  // as notas tocaram
      }
      CHECK_FALSE(p->crashed());
      MESSAGE(d.name << ": pico " << peak << ", " << p->paramCount() << " parâmetros, latência "
                     << p->latencySamples());

      // Estado: muda um parâmetro, salva, restaura em outra instância.
      plugins::ParamInfo param;
      if (!pickParam(*p, &param)) {
        MESSAGE(d.name << ": sem parâmetro contínuo para mudar");
        continue;
      }
      const double original = p->paramValue(param.id);
      const double target = original < 0.5 ? 0.8 : 0.2;
      p->setParam(param.id, target);
      REQUIRE_FALSE_MESSAGE(p->crashed(), "setParam");
      play(*p, d.isInstrument);
      REQUIRE_FALSE_MESSAGE(p->crashed(), "processar com o parâmetro novo");
      p->idle();
      REQUIRE_FALSE_MESSAGE(p->crashed(), "idle");
      const double set = p->paramValue(param.id);
      const std::vector<std::uint8_t> state = p->saveState();
      REQUIRE_FALSE_MESSAGE(p->crashed(), "saveState");
      REQUIRE_FALSE(state.empty());
      auto q = create(d, isolated);
      REQUIRE(q != nullptr);
      REQUIRE(q->prepare(kRate, kBlock, mode));
      REQUIRE(q->loadState(state));
      // Parâmetros discretos que se declaram contínuos (o "Osc1 Octave" do Odin 2)
      // voltam no degrau mais próximo: o restaurado tem de estar mais perto do
      // valor mudado que do original, não idêntico.
      const double restored = q->paramValue(param.id);
      CHECK(std::fabs(restored - set) < std::fabs(original - set));
      CHECK(std::fabs(restored - set) <= 0.1);
      CHECK(play(*q, d.isInstrument) >= 0.0f);
      CHECK_FALSE(q->crashed());
      MESSAGE(d.name << ": parâmetro \"" << param.name << "\" " << original << " -> " << set
                     << ", restaurado como " << restored << " (estado de " << state.size()
                     << " bytes)");
    }
  }
}

}  // namespace

TEST_CASE(
    "terceiros: VST3 carregam, abrem o editor, processam e levam o estado para outra instância") {
  checkThirdParty(plugins::PluginFormat::Vst3, false);
}

TEST_CASE(
    "terceiros: CLAP carregam, abrem o editor, processam e levam o estado para outra instância") {
  checkThirdParty(plugins::PluginFormat::Clap, false);
}

TEST_CASE("terceiros: os mesmos VST3 e CLAP isolados em naar-plughost.exe") {
  checkThirdParty(plugins::PluginFormat::Vst3, true);
  checkThirdParty(plugins::PluginFormat::Clap, true);
}
