// Host OFX (etapa 8, seção 8) com o naar-ofx-test: descrição, parâmetros,
// os três contextos, conversão de profundidade, cadeias, escala de
// renderização, edição (InstanceChanged) e renderização em várias threads.
// Etapa 9: OpenGL, contexto geral, overlays e efeitos isolados no
// naar-ofxhost.exe.

#include <doctest/doctest.h>
#include <windows.h>
// Depois do windows.h.
#include <tlhelp32.h>

#include <algorithm>
#include <barrier>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <vector>

#include "ofx/gl.h"
#include "ofx/host.h"
#include "ofx/isolated.h"
#include "ofx_support.h"

using namespace naar;
using naar::video::CpuImage;
using naar::video::EffectHost;
using naar::video::EffectRef;

namespace {

const ofx::PluginInfo* findPlugin(const std::vector<ofx::PluginInfo>& all, const std::string& id) {
  for (const ofx::PluginInfo& p : all) {
    if (p.id == id) {
      return &p;
    }
  }
  return nullptr;
}

const ofx::ParamInfo* findParam(const std::vector<ofx::ParamInfo>& all, const std::string& name) {
  for (const ofx::ParamInfo& p : all) {
    if (p.name == name) {
      return &p;
    }
  }
  return nullptr;
}

// Gradiente opaco: vermelho cresce para a direita, verde para cima.
CpuImage gradient(int w, int h) {
  CpuImage img;
  img.resize(w, h);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      float* p = img.row(y) + static_cast<std::size_t>(x) * 4;
      p[0] = static_cast<float>(x) / static_cast<float>(w);
      p[1] = static_cast<float>(y) / static_cast<float>(h);
      p[2] = 0.5f;
      p[3] = 1.0f;
    }
  }
  return img;
}

CpuImage solid(int w, int h, float r, float g, float b, float a) {
  CpuImage img;
  img.resize(w, h);
  for (std::size_t i = 0; i < img.pixels.size(); i += 4) {
    img.pixels[i] = r;
    img.pixels[i + 1] = g;
    img.pixels[i + 2] = b;
    img.pixels[i + 3] = a;
  }
  return img;
}

std::unique_ptr<video::EffectChain> chain(ofx::Host& host, EffectHost::Context context,
                                          std::vector<EffectRef> effects, int w, int h) {
  static std::vector<EffectRef> keep;  // o span do Setup aponta para cá
  keep = std::move(effects);
  EffectHost::Setup s;
  s.context = context;
  s.effects = keep;
  s.projectWidth = w;
  s.projectHeight = h;
  s.sourceWidth = w;
  s.sourceHeight = h;
  s.frameRate = {30, 1};
  s.frames = 300;
  std::string error;
  auto c = host.create(s, &error);
  REQUIRE_MESSAGE(c != nullptr, error);
  return c;
}

bool render(video::EffectChain& c, double frame, const CpuImage* a, const CpuImage* b,
            CpuImage* out, double progress = 0.0, double scale = 1.0) {
  video::EffectChain::Frame f;
  f.time = frame;
  f.curveTime = framesToFlicks(static_cast<std::int64_t>(frame), {30, 1});
  f.progress = progress;
  f.renderScale = scale;
  std::string error;
  const bool ok = c.render(f, a, b, out, &error);
  CHECK_MESSAGE(ok, error);
  return ok;
}

}  // namespace

TEST_CASE("OFX: o naar-ofx-test descreve os seis plugins com os parâmetros") {
  std::vector<ofx::PluginInfo> all;
  std::string error;
  REQUIRE_MESSAGE(ofx::describeBinary(test::ofxTestBinary(), &all, &error), error);
  REQUIRE(all.size() == 6);

  const ofx::PluginInfo* f = findPlugin(all, test::kOfxFilter);
  REQUIRE(f != nullptr);
  CHECK(f->label == "NAAR Teste: Filtro");
  CHECK(f->grouping == "NAAR");
  CHECK(f->versionMajor == 1);
  REQUIRE(f->contexts.size() == 1);
  CHECK(f->contexts[0].context == EffectHost::Context::Filter);
  const auto& params = f->contexts[0].params;
  const ofx::ParamInfo* value = findParam(params, "valor");
  REQUIRE(value != nullptr);
  CHECK(value->kind == ofx::ParamKind::Double);
  CHECK(value->label == "Valor");
  CHECK(value->defaults == std::vector<double>{0.5});
  CHECK(value->low == std::vector<double>{0.0});
  CHECK(value->high == std::vector<double>{1.0});
  CHECK(value->animates);
  CHECK(value->parent.empty());
  const ofx::ParamInfo* mode = findParam(params, "modo");
  REQUIRE(mode != nullptr);
  CHECK(mode->kind == ofx::ParamKind::Choice);
  CHECK(mode->options == std::vector<std::string>{"Copiar", "Inverter"});
  CHECK(mode->integer);
  CHECK(mode->fromUnit(0, 1.0) == 1.0);
  CHECK(findParam(params, "zerar")->kind == ofx::ParamKind::PushButton);
  CHECK(findParam(params, "rotulo")->kind == ofx::ParamKind::String);
  CHECK(findParam(params, "Controles")->kind == ofx::ParamKind::Page);

  const ofx::PluginInfo* g = findPlugin(all, test::kOfxGenerator);
  REQUIRE(g != nullptr);
  REQUIRE(g->find(EffectHost::Context::Generator) != nullptr);
  const ofx::ParamInfo* colour = findParam(g->contexts[0].params, "cor");
  REQUIRE(colour != nullptr);
  CHECK(colour->kind == ofx::ParamKind::Rgba);
  CHECK(colour->dimension == 4);
  CHECK(colour->defaults == std::vector<double>{0.25, 0.5, 0.75, 1.0});

  const ofx::PluginInfo* t = findPlugin(all, test::kOfxTransition);
  REQUIRE(t != nullptr);
  REQUIRE(t->find(EffectHost::Context::Transition) != nullptr);
  // O parâmetro "Transition" é do host: não aparece como controle.
  const ofx::ParamInfo* progress = findParam(t->contexts[0].params, "Transition");
  REQUIRE(progress != nullptr);
  CHECK(progress->secret);

  CHECK(findPlugin(all, test::kOfxBytes) != nullptr);

  // Contexto geral: as entradas, a principal primeiro.
  const ofx::PluginInfo* mix = findPlugin(all, test::kOfxMix);
  REQUIRE(mix != nullptr);
  CHECK(mix->find(EffectHost::Context::Filter) == nullptr);
  const ofx::PluginInfo::Context* general = mix->find(EffectHost::Context::General);
  REQUIRE(general != nullptr);
  REQUIRE(general->inputs.size() == 2);
  CHECK(general->inputs[0].name == "Source");
  CHECK(general->inputs[1].name == "Matte");
  CHECK(general->inputs[1].label == "Máscara");
  CHECK_FALSE(general->inputs[1].optional);

  // Um binário que não existe falha sem derrubar nada.
  std::vector<ofx::PluginInfo> none;
  CHECK_FALSE(ofx::describeBinary("C:/nao/existe.ofx", &none, &error));
  CHECK(none.empty());
}

TEST_CASE("OFX: filtro copia a entrada e desenha o quadro e o valor; curva anima o valor") {
  ofx::Host host;
  EffectRef e = test::ofxEffect(test::kOfxFilter);
  e.params = {{"valor", {0.25}, ""}};
  auto c = chain(host, EffectHost::Context::Filter, {e}, 320, 180);
  const CpuImage in = gradient(320, 180);
  CpuImage out;
  out.resize(320, 180);
  REQUIRE(render(*c, 7, &in, nullptr, &out));
  const test::OfxMarks m = test::readOfxMarks(out, 16);
  CHECK(m.frame == 7);
  CHECK(m.value == 250);
  // Abaixo dos blocos, a entrada passa igual.
  for (int y = 0; y < 180 - 32; y += 7) {
    for (int x = 0; x < 320; x += 11) {
      for (int k = 0; k < 4; ++k) {
        CHECK(out.row(y)[x * 4 + k] == doctest::Approx(in.row(y)[x * 4 + k]));
      }
    }
  }

  // A curva (0..1 na faixa do parâmetro) vence o valor fixo: 0 no quadro 0,
  // 1 no quadro 30.
  EffectRef animated = e;
  animated.curves = {
      {"valor",
       0,
       {{0, 0.0, CurveShape::Linear}, {framesToFlicks(30, {30, 1}), 1.0, CurveShape::Linear}}}};
  auto ca = chain(host, EffectHost::Context::Filter, {animated}, 320, 180);
  REQUIRE(render(*ca, 15, &in, nullptr, &out));
  CHECK(test::readOfxMarks(out, 16).value == 500);
  REQUIRE(render(*ca, 30, &in, nullptr, &out));
  CHECK(test::readOfxMarks(out, 16).value == 1000);

  // Escala 1/2: a imagem tem metade do tamanho e os blocos também.
  CpuImage half = gradient(160, 90);
  CpuImage small;
  small.resize(160, 90);
  REQUIRE(render(*c, 9, &half, nullptr, &small, 0.0, 0.5));
  const test::OfxMarks hm = test::readOfxMarks(small, 8);
  CHECK(hm.frame == 9);
  CHECK(hm.value == 250);

  // Modo "inverter".
  EffectRef inv = e;
  inv.params.push_back({"modo", {1.0}, ""});
  auto ci = chain(host, EffectHost::Context::Filter, {inv}, 320, 180);
  REQUIRE(render(*ci, 1, &in, nullptr, &out));
  CHECK(out.row(10)[std::size_t{100} * 4] ==
        doctest::Approx(1.0f - in.row(10)[std::size_t{100} * 4]));
  c->purge();
}

TEST_CASE("OFX: cadeia de dois filtros e o filtro de 8 bits RGB (o host converte)") {
  ofx::Host host;
  EffectRef inv = test::ofxEffect(test::kOfxFilter);
  inv.params = {{"modo", {1.0}, ""}, {"valor", {0.125}, ""}};
  EffectRef bytes = test::ofxEffect(test::kOfxBytes);
  bytes.params = {{"valor", {0.75}, ""}};
  auto c = chain(host, EffectHost::Context::Filter, {inv, bytes}, 256, 128);
  const CpuImage in = gradient(256, 128);
  CpuImage out;
  out.resize(256, 128);
  REQUIRE(render(*c, 42, &in, nullptr, &out));
  // O último efeito desenha por cima: o valor é o dele.
  const test::OfxMarks m = test::readOfxMarks(out, 16);
  CHECK(m.frame == 42);
  CHECK(m.value == 750);
  // A entrada invertida, quantizada a 8 bits; alfa volta 1 (RGB).
  for (int y = 0; y < 128 - 32; y += 5) {
    for (int x = 0; x < 256; x += 9) {
      const float* o = out.row(y) + static_cast<std::size_t>(x) * 4;
      const float* i = in.row(y) + static_cast<std::size_t>(x) * 4;
      CHECK(std::abs(o[0] - (1.0f - i[0])) <= 1.0f / 255.0f + 1e-6f);
      CHECK(std::abs(o[1] - (1.0f - i[1])) <= 1.0f / 255.0f + 1e-6f);
      CHECK(o[3] == 1.0f);
    }
  }
}

TEST_CASE("OFX: gerador pinta a cor e a transição mistura pelo progresso") {
  ofx::Host host;
  EffectRef g = test::ofxEffect(test::kOfxGenerator);
  g.params = {{"cor", {1.0, 0.0, 0.5, 1.0}, ""}, {"valor", {0.001}, ""}};
  auto gc = chain(host, EffectHost::Context::Generator, {g}, 320, 180);
  CpuImage out;
  out.resize(320, 180);
  REQUIRE(render(*gc, 3, nullptr, nullptr, &out));
  CHECK(out.row(10)[std::size_t{50} * 4] == doctest::Approx(1.0f));
  CHECK(out.row(10)[std::size_t{50} * 4 + 1] == doctest::Approx(0.0f));
  CHECK(out.row(10)[std::size_t{50} * 4 + 2] == doctest::Approx(0.5f));
  const test::OfxMarks gm = test::readOfxMarks(out, 16);
  CHECK(gm.frame == 3);
  CHECK(gm.value == 1);

  auto tc = chain(host, EffectHost::Context::Transition, {test::ofxEffect(test::kOfxTransition)},
                  320, 180);
  const CpuImage a = solid(320, 180, 1.0f, 0.0f, 0.0f, 1.0f);
  const CpuImage b = solid(320, 180, 0.0f, 0.0f, 1.0f, 1.0f);
  REQUIRE(render(*tc, 12, &a, &b, &out, 0.3));
  CHECK(out.row(5)[std::size_t{20} * 4] == doctest::Approx(0.7f));
  CHECK(out.row(5)[std::size_t{20} * 4 + 2] == doctest::Approx(0.3f));
  const test::OfxMarks tm = test::readOfxMarks(out, 16);
  CHECK(tm.frame == 12);
  CHECK(tm.value == 300);
}

TEST_CASE("OFX: contexto geral na cadeia: a Matte vem de fora, de outro tamanho (etapa 9)") {
  ofx::Host host;
  // Um filtro comum e depois a mistura no contexto geral: a imagem da cadeia
  // vai para a Source e a Matte vem pelo Frame::inputs.
  EffectRef f = test::ofxEffect(test::kOfxFilter);
  f.slot = 1;
  f.params = {{"modo", {1.0}, ""}};  // inverte: vermelho vira ciano
  EffectRef m = test::ofxEffect(test::kOfxMix);
  m.slot = 2;
  m.general = true;
  m.inputs = {{"Matte", 0}};
  m.params = {{"valor", {0.25}, ""}};
  auto c = chain(host, EffectHost::Context::Filter, {f, m}, 320, 180);
  const CpuImage a = solid(320, 180, 1.0f, 0.0f, 0.0f, 1.0f);
  const CpuImage matte = solid(160, 90, 0.0f, 0.0f, 1.0f, 1.0f);  // metade do tamanho
  const video::EffectInputImage inputs[] = {{2, "Matte", &matte}, {1, "Matte", nullptr}};
  CpuImage out;
  out.resize(320, 180);
  video::EffectChain::Frame frame;
  frame.time = 7;
  frame.curveTime = framesToFlicks(7, {30, 1});
  frame.inputs = inputs;
  std::string error;
  REQUIRE_MESSAGE(c->render(frame, &a, nullptr, &out, &error), error);
  // ciano (0, 1, 1) * 0,75 + azul (0, 0, 1) * 0,25
  const float* p = out.row(90) + std::size_t{160} * 4;
  CHECK(p[0] == doctest::Approx(0.0f));
  CHECK(p[1] == doctest::Approx(0.75f));
  CHECK(p[2] == doctest::Approx(1.0f));
  CHECK(p[3] == doctest::Approx(1.0f));
  CHECK(test::readOfxMarks(out, 16).value == 250);

  // Sem a imagem da Matte (a trilha não mostra nada): a mistura recebe a
  // entrada vazia, transparente.
  frame.inputs = {};
  REQUIRE_MESSAGE(c->render(frame, &a, nullptr, &out, &error), error);
  CHECK(out.row(90)[std::size_t{160} * 4 + 1] == doctest::Approx(0.75f));
  CHECK(out.row(90)[std::size_t{160} * 4 + 3] == doctest::Approx(0.75f));
}

TEST_CASE("OFX: o editor manda InstanceChanged e devolve o que o plugin mudou") {
  ofx::Host host;
  EffectRef e = test::ofxEffect(test::kOfxFilter);
  e.params = {{"valor", {0.8}, ""}};
  std::string error;
  auto ed = host.edit(e, EffectHost::Context::Filter, 640, 360, {30, 1}, 100, &error);
  REQUIRE_MESSAGE(ed != nullptr, error);
  std::vector<video::ParamSetting> v = ed->values();
  REQUIRE(v.size() == 1);
  CHECK(v[0].name == "valor");
  CHECK(v[0].numbers == std::vector<double>{0.8});

  v = ed->set({"modo", {1.0}, ""}, 0.0);
  REQUIRE(v.size() == 2);
  v = ed->set({"rotulo", {}, "olá"}, 0.0);
  REQUIRE(v.size() == 3);
  // "zerar" põe o valor no 0 (padrão 0.5): continua diferente do padrão.
  v = ed->press("zerar", 0.0);
  const auto valor = std::find_if(v.begin(), v.end(),
                                  [](const video::ParamSetting& s) { return s.name == "valor"; });
  REQUIRE(valor != v.end());
  CHECK(valor->numbers == std::vector<double>{0.0});
  // Valor fora dos limites é recortado.
  v = ed->set({"valor", {7.0}, ""}, 0.0);
  const auto clipped = std::find_if(v.begin(), v.end(),
                                    [](const video::ParamSetting& s) { return s.name == "valor"; });
  REQUIRE(clipped != v.end());
  CHECK(clipped->numbers == std::vector<double>{1.0});
  CHECK(findParam(ed->params(), "valor") != nullptr);
  // As opções da escolha, para o controle do inspetor.
  const std::vector<ofx::ParamInfo> params = ed->params();
  const ofx::ParamInfo* mode = findParam(params, "modo");
  REQUIRE(mode != nullptr);
  CHECK(mode->options == std::vector<std::string>{"Copiar", "Inverter"});
}

TEST_CASE("OFX: várias cadeias renderizam em paralelo (fully safe e unsafe)") {
  ofx::Host host;
  constexpr int kThreads = 4;
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  std::vector<int> failures(kThreads, 0);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      EffectRef e = test::ofxEffect(t % 2 == 0 ? test::kOfxFilter : test::kOfxBytes);
      e.params = {{"valor", {0.001 * t}, ""}};
      static_assert(kThreads < 10);
      std::vector<EffectRef> one = {e};
      EffectHost::Setup s;
      s.context = EffectHost::Context::Filter;
      s.effects = one;
      s.projectWidth = 640;
      s.projectHeight = 360;
      s.sourceWidth = 640;
      s.sourceHeight = 360;
      s.frames = 100;
      std::string error;
      auto c = host.create(s, &error);
      if (c == nullptr) {
        failures[static_cast<std::size_t>(t)] = 1000;
        return;
      }
      const CpuImage in = gradient(640, 360);
      CpuImage out;
      out.resize(640, 360);
      for (int f = 0; f < 20; ++f) {
        video::EffectChain::Frame fr;
        fr.time = f;
        if (!c->render(fr, &in, nullptr, &out, &error)) {
          ++failures[static_cast<std::size_t>(t)];
          continue;
        }
        const test::OfxMarks m = test::readOfxMarks(out, 16);
        if (m.frame != f || m.value != t) {
          ++failures[static_cast<std::size_t>(t)];
        }
      }
    });
  }
  for (std::thread& th : threads) {
    th.join();
  }
  for (int t = 0; t < kThreads; ++t) {
    CHECK_MESSAGE(failures[static_cast<std::size_t>(t)] == 0, "thread " << t);
  }
}

// D-115: os plugins de um binário dividem as globais dele (a biblioteca de
// apoio do OpenFX guarda ali as suítes do host e a contagem de Loads). Cada
// thread tem o próprio host, então o binário também carrega e descarrega com
// as outras no meio.
TEST_CASE("OFX: efeitos do mesmo binário carregam e descarregam em paralelo") {
  constexpr int kThreads = 4;
  constexpr int kRounds = 100;
  std::barrier gate(kThreads);
  std::vector<int> failures(kThreads, 0);
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      const CpuImage in = gradient(64, 48);
      for (int round = 0; round < kRounds; ++round) {
        std::vector<EffectRef> one = {
            test::ofxEffect(t % 2 == 0 ? test::kOfxFilter : test::kOfxBytes)};
        EffectHost::Setup s;
        s.context = EffectHost::Context::Filter;
        s.effects = one;
        s.projectWidth = 64;
        s.projectHeight = 48;
        s.sourceWidth = 64;
        s.sourceHeight = 48;
        s.frames = 1;
        gate.arrive_and_wait();
        ofx::Host host;
        std::string error;
        auto c = host.create(s, &error);
        CpuImage out;
        out.resize(64, 48);
        if (c == nullptr || !c->render({}, &in, nullptr, &out, &error)) {
          ++failures[static_cast<std::size_t>(t)];
        }
      }
    });
  }
  for (std::thread& th : threads) {
    th.join();
  }
  for (int t = 0; t < kThreads; ++t) {
    CHECK_MESSAGE(failures[static_cast<std::size_t>(t)] == 0, "thread " << t);
  }
}

TEST_CASE("OFX: pastas de plugins e busca de bundles") {
  const std::vector<std::filesystem::path> folders = ofx::pluginFolders();
  CHECK_FALSE(folders.empty());  // %CommonProgramFiles%\OFX\Plugins
  const std::filesystem::path bundleRoot =
      test::ofxTestBinary().parent_path().parent_path().parent_path().parent_path();
  std::vector<std::filesystem::path> found = ofx::findBinaries({&bundleRoot, 1});
  // O naar-ofx-test e o naar-ofx-crash (o que cai no Describe).
  std::vector<std::string> names;
  names.reserve(found.size());
  for (const std::filesystem::path& f : found) {
    names.push_back(f.filename().string());
  }
  std::sort(names.begin(), names.end());
  CHECK(names == std::vector<std::string>{"naar-ofx-crash.ofx", "naar-ofx-test.ofx"});
}

// --- Plugins de terceiros da seção 15 ------------------------------------------
// Exemplos do SDK do OpenFX e openfx-misc, instalados por
// tools/install_test_plugins.ps1 -Ofx. NAAR_THIRD_PARTY_OFX: as pastas, separadas
// por ';' (sem ela o teste não roda).

namespace {

std::vector<std::filesystem::path> thirdPartyFolders() {
  std::vector<std::filesystem::path> out;
  wchar_t buf[4096] = {};
  const DWORD n = GetEnvironmentVariableW(L"NAAR_THIRD_PARTY_OFX", buf, 4096);
  if (n == 0 || n >= 4096) {
    return out;
  }
  std::wstring all(buf, n);
  std::size_t start = 0;
  while (start <= all.size()) {
    const std::size_t end = std::min(all.find(L';', start), all.size());
    if (end > start) {
      out.emplace_back(all.substr(start, end - start));
    }
    start = end + 1;
  }
  return out;
}

const char* contextKey(EffectHost::Context c) {
  switch (c) {
    case EffectHost::Context::Generator:
      return "gerador";
    case EffectHost::Context::Transition:
      return "transição";
    case EffectHost::Context::General:
      return "geral";
    default:
      return "filtro";
  }
}

}  // namespace

TEST_CASE(
    "terceiros: plugins OFX do SDK e do openfx-misc carregam, mostram os parâmetros e "
    "renderizam (critério 1)") {
  const std::vector<std::filesystem::path> folders = thirdPartyFolders();
  if (folders.empty()) {
    MESSAGE("NAAR_THIRD_PARTY_OFX não definida; plugins OFX de terceiros não testados");
    return;
  }
  const std::vector<std::filesystem::path> binaries = ofx::findBinaries(folders);
  REQUIRE_FALSE(binaries.empty());
  // 640x360: o exemplo ColourSpace do SDK escreve o texto 250 linhas abaixo do
  // topo sem conferir a borda; em quadros mais baixos ele sai do buffer.
  constexpr int kW = 640;
  constexpr int kH = 360;
  const CpuImage a = gradient(kW, kH);
  const CpuImage b = solid(kW, kH, 0.2f, 0.4f, 0.6f, 1.0f);
  ofx::Host host;
  int described = 0;
  int rendered = 0;
  int params = 0;
  std::vector<std::string> ids;
  std::vector<std::string> failures;
  for (const std::filesystem::path& bin : binaries) {
    std::vector<ofx::PluginInfo> plugins;
    std::string error;
    if (!ofx::describeBinary(bin, &plugins, &error)) {
      failures.push_back(bin.filename().string() + ": " + error);
      continue;
    }
    for (const ofx::PluginInfo& p : plugins) {
      ++described;
      for (const ofx::PluginInfo::Context& ctx : p.contexts) {
        params += static_cast<int>(ctx.params.size());
        EffectRef e;
        e.slot = 1;
        e.pluginId = p.id;
        e.versionMajor = p.versionMajor;
        e.path = p.path;
        // Geral: um filtro da cadeia com todas as entradas extras ligadas,
        // cada uma com a imagem b.
        const bool general = ctx.context == EffectHost::Context::General;
        std::vector<video::EffectInputImage> extras;
        if (general) {
          e.general = true;
          for (std::size_t k = 1; k < ctx.inputs.size(); ++k) {
            e.inputs.push_back({ctx.inputs[k].name, 0});
            extras.push_back({1, ctx.inputs[k].name, &b});
          }
        }
        static std::vector<EffectRef> keep;
        keep = {e};
        EffectHost::Setup s;
        s.context = general ? EffectHost::Context::Filter : ctx.context;
        s.effects = keep;
        s.projectWidth = kW;
        s.projectHeight = kH;
        s.sourceWidth = kW;
        s.sourceHeight = kH;
        s.frameRate = {30, 1};
        s.frames = 30;
        const std::string what = p.id + " (" + contextKey(ctx.context) + ")";
        auto c = host.create(s, &error);
        if (c == nullptr) {
          failures.push_back(std::format("{}: {}", what, error));
          continue;
        }
        CpuImage out;
        out.resize(kW, kH);
        video::EffectChain::Frame f;
        f.time = 3.0;
        f.curveTime = framesToFlicks(3, {30, 1});
        f.progress = 0.5;
        f.inputs = extras;
        const bool generator = ctx.context == EffectHost::Context::Generator;
        const bool transition = ctx.context == EffectHost::Context::Transition;
        if (!c->render(f, generator ? nullptr : &a, transition ? &b : nullptr, &out, &error)) {
          failures.push_back(std::format("{}: {}", what, error));
          continue;
        }
        const bool finite = std::all_of(out.pixels.begin(), out.pixels.end(),
                                        [](float v) { return std::isfinite(v); });
        if (!finite) {
          failures.push_back(what + ": pixels inválidos (NaN ou infinito)");
          continue;
        }
        ++rendered;
        ids.push_back(what);
        if (GetEnvironmentVariableW(L"NAAR_OFX_LISTAR", nullptr, 0) != 0) {
          MESSAGE("renderizou: " << what);
        }
      }
    }
  }
  std::string list;
  for (const std::string& f : failures) {
    list += "\n  " + f;
  }
  MESSAGE(binaries.size() << " binários, " << described << " plugins, " << params << " parâmetros, "
                          << rendered << " contextos renderizaram; recusados:" << list);
  CHECK(described > 0);
  CHECK(params > 0);
  CHECK(rendered > 0);
  // Os da seção 15 que o NAAR precisa: cada um carrega e renderiza.
  for (const char* id : {
           "uk.co.thefoundry.BasicGainPlugin (filtro)",               // SDK: Basic
           "uk.co.thefoundry.OfxInvertExample (filtro)",              // SDK: Invert
           "uk.co.thefoundry.GeneratorExample (gerador)",             // SDK: Generator
           "io.aswf.openfx.example.ColourspacePluginBasic (filtro)",  // SDK 1.5: StrChoice
           "net.sf.openfx.Invert (filtro)",                           // openfx-misc
           "net.sf.openfx.ColorCorrectPlugin (filtro)", "net.sf.openfx.TransformPlugin (filtro)",
           "net.sf.openfx.ShufflePlugin (filtro)", "net.sf.openfx.CheckerBoardPlugin (gerador)",
           "net.sf.openfx.DissolvePlugin (transição)",
           "net.sf.cimg.CImgBlur (filtro)",  // openfx-misc: CImg
       }) {
    CAPTURE(id);
    CHECK(std::find(ids.begin(), ids.end(), std::string(id)) != ids.end());
  }
  // Recusas conhecidas, todas do lado do plugin (D-097): o PIK pede a entrada
  // C (placa limpa), que o contexto de filtro não tem; o exemplo OpenGL só
  // renderiza por OpenGL; o PropertyTestPlugin exige inArgs no
  // GetClipPreferences, que a especificação manda nulo.
  for (const std::string& f : failures) {
    CAPTURE(f);
    const bool known =
        f.starts_with("net.sf.openfx.PIK ") ||
        (!ofx::gl::info().available && f.starts_with("com.genarts:OpenGLSamplePlugin ")) ||
        f.starts_with("net.sf.openfx:PropertyTestPlugin ");
    CHECK(known);
  }
}

namespace {

// O primeiro plugin com o id nos binários de terceiros.
bool findThirdParty(const std::string& id, ofx::PluginInfo* found) {
  for (const std::filesystem::path& bin : ofx::findBinaries(thirdPartyFolders())) {
    std::vector<ofx::PluginInfo> plugins;
    std::string error;
    if (!ofx::describeBinary(bin, &plugins, &error)) {
      continue;
    }
    for (const ofx::PluginInfo& p : plugins) {
      if (p.id == id) {
        *found = p;
        return true;
      }
    }
  }
  return false;
}

std::unique_ptr<video::EffectChain> thirdPartyFilter(ofx::Host& host, const ofx::PluginInfo& p,
                                                     int w, int h, std::string* error) {
  EffectRef e;
  e.slot = 1;
  e.pluginId = p.id;
  e.versionMajor = p.versionMajor;
  e.path = p.path;
  static std::vector<EffectRef> keep;
  keep = {e};
  EffectHost::Setup s;
  s.context = EffectHost::Context::Filter;
  s.effects = keep;
  s.projectWidth = w;
  s.projectHeight = h;
  s.sourceWidth = w;
  s.sourceHeight = h;
  s.frameRate = {30, 1};
  s.frames = 30;
  return host.create(s, error);
}

}  // namespace

TEST_CASE("GPU: o exemplo OpenGL do SDK e o Shadertoy renderizam por OpenGL (etapa 9)") {
  if (thirdPartyFolders().empty()) {
    MESSAGE("NAAR_THIRD_PARTY_OFX não definida; renderização OFX por OpenGL não testada");
    return;
  }
  const ofx::gl::Info& gl = ofx::gl::info();
  ofx::PluginInfo sample;
  REQUIRE(findThirdParty("com.genarts:OpenGLSamplePlugin", &sample));
  constexpr int kW = 640;
  constexpr int kH = 360;
  const CpuImage a = gradient(kW, kH);
  ofx::Host host;
  std::string error;
  auto c = thirdPartyFilter(host, sample, kW, kH, &error);
  REQUIRE_MESSAGE(c != nullptr, error);
  CpuImage out;
  out.resize(kW, kH);
  video::EffectChain::Frame f;
  f.time = 3.0;
  f.curveTime = framesToFlicks(3, {30, 1});
  const bool rendered = c->render(f, &a, nullptr, &out, &error);
  if (!gl.available) {
    // Sem OpenGL 3.0 (o runner do CI): o plugin, que só renderiza por OpenGL,
    // é recusado com o motivo.
    MESSAGE("sem OpenGL: " << gl.reason);
    CHECK_FALSE(rendered);
    CHECK(error.find("OpenGL") != std::string::npos);
    return;
  }
  MESSAGE("OpenGL: " << gl.renderer << " (" << gl.version << ")");
  REQUIRE_MESSAGE(rendered, error);
  const auto pixel = [&](const CpuImage& img, int x, int y) {
    const float* p = img.row(y) + static_cast<std::size_t>(x) * 4;
    return std::vector<float>{p[0], p[1], p[2], p[3]};
  };
  // O retângulo vermelho opaco de (10, 10) a (200, 100), em pixels a partir
  // do canto de baixo; fora dele, a entrada desenhada pela textura.
  CHECK(pixel(out, 100, 50) == std::vector<float>{1.0f, 0.0f, 0.0f, 1.0f});
  CHECK(pixel(out, 15, 95) == std::vector<float>{1.0f, 0.0f, 0.0f, 1.0f});
  for (const auto& [x, y] : {std::pair{400, 300}, std::pair{5, 5}, std::pair{639, 359}}) {
    CAPTURE(x);
    CAPTURE(y);
    const std::vector<float> got = pixel(out, x, y);
    const std::vector<float> want = pixel(a, x, y);
    for (std::size_t i = 0; i < 4; ++i) {
      CHECK(got[i] == doctest::Approx(want[i]).epsilon(0.002));
    }
  }

  // Shadertoy (openfx-misc): GLSL no contexto da instância. O sombreador
  // padrão mistura a entrada com um seno; o resultado é opaco e muda com a
  // entrada.
  ofx::PluginInfo shadertoy;
  REQUIRE(findThirdParty("net.sf.openfx.Shadertoy", &shadertoy));
  auto s = thirdPartyFilter(host, shadertoy, kW, kH, &error);
  REQUIRE_MESSAGE(s != nullptr, error);
  CpuImage first;
  first.resize(kW, kH);
  REQUIRE_MESSAGE(s->render(f, &a, nullptr, &first, &error), error);
  const CpuImage black = solid(kW, kH, 0.0f, 0.0f, 0.0f, 1.0f);
  CpuImage second;
  second.resize(kW, kH);
  REQUIRE_MESSAGE(s->render(f, &black, nullptr, &second, &error), error);
  double difference = 0.0;
  for (std::size_t i = 0; i < first.pixels.size(); i += 4) {
    CHECK(first.pixels[i + 3] == 1.0f);
    difference += std::abs(first.pixels[i] - second.pixels[i]);
  }
  // Metade da entrada entra na mistura: o vermelho médio do gradiente é 0,5.
  CHECK(difference / (kW * kH) == doctest::Approx(0.25).epsilon(0.05));
}

namespace {

// Pixel RGBA de 8 bits de um overlay (linhas de cima para baixo).
const std::uint8_t* overlayPixel(const std::vector<std::uint8_t>& rgba, int w, int x, int y) {
  return rgba.data() +
         (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) *
             4;
}

}  // namespace

TEST_CASE(
    "OFX: overlay do naar-ofx-test: desenha o quadrado e o mouse arrasta o centro (etapa 9)") {
  ofx::Host host;
  std::string error;
  auto ed = host.edit(test::ofxEffect(test::kOfxFilter), EffectHost::Context::Filter, 1920, 1080,
                      {30, 1}, 90, &error);
  REQUIRE_MESSAGE(ed != nullptr, error);
  REQUIRE_MESSAGE(ed->hasOverlay(), ed->overlayError());
  CHECK(ed->width() == 1920);
  CHECK(ed->height() == 1080);
  // Área de 480x270: um pixel da tela são 4 do quadro.
  constexpr int kW = 480;
  constexpr int kH = 270;

  // Longe do quadrado (100, 100): o plugin não usa o evento.
  CHECK_FALSE(ed->pen(ofx::PenEvent::Down, 0, kW, kH, 1000.0, 1000.0));
  CHECK_FALSE(ed->pen(ofx::PenEvent::Up, 0, kW, kH, 1000.0, 1000.0));
  (void)ed->overlayChanged();

  // Pega a 6 pixels da tela do centro (24 do quadro), arrasta e solta.
  CHECK(ed->pen(ofx::PenEvent::Down, 0, kW, kH, 124.0, 76.0));
  CHECK(ed->pen(ofx::PenEvent::Motion, 0, kW, kH, 300.0, 200.0));
  CHECK(ed->overlayChanged());
  CHECK(ed->pen(ofx::PenEvent::Up, 0, kW, kH, 300.0, 200.0));
  bool moved = false;
  for (const video::ParamSetting& v : ed->values()) {
    if (v.name == "centro") {
      CHECK(v.numbers == std::vector<double>{300.0, 200.0});
      moved = true;
    }
  }
  CHECK(moved);
  // Fora do quadrado novo, o mouse passa sem efeito.
  CHECK_FALSE(ed->pen(ofx::PenEvent::Down, 0, kW, kH, 100.0, 100.0));

  std::vector<std::uint8_t> rgba;
  if (!ofx::gl::info().available) {
    CHECK_FALSE(ed->drawOverlay(0, kW, kH, &rgba, &error));
    CHECK(error.find("OpenGL") != std::string::npos);
  } else {
    REQUIRE_MESSAGE(ed->drawOverlay(0, kW, kH, &rgba, &error), error);
    REQUIRE(rgba.size() == std::size_t{kW} * kH * 4);
    // O centro (300, 200) do quadro é o pixel (75, 50) da área, contado de
    // baixo: a linha 220 de cima. O quadrado tem 16 pixels da tela.
    const std::uint8_t* c = overlayPixel(rgba, kW, 75, kH - 50);
    CHECK(c[0] == 0);
    CHECK(c[1] == 255);
    CHECK(c[2] == 0);
    CHECK(c[3] == 255);
    CHECK(overlayPixel(rgba, kW, 75 + 5, kH - 50 - 5)[1] == 255);
    CHECK(overlayPixel(rgba, kW, 75 + 12, kH - 50)[3] == 0);
    CHECK(overlayPixel(rgba, kW, 5, 5)[3] == 0);
    int opaque = 0;
    for (std::size_t k = 3; k < rgba.size(); k += 4) {
      opaque += rgba[k] != 0 ? 1 : 0;
    }
    CHECK(opaque >= 15 * 15);
    CHECK(opaque <= 17 * 17);
  }

  // Plugin sem overlay.
  auto gen = host.edit(test::ofxEffect(test::kOfxGenerator), EffectHost::Context::Generator, 1920,
                       1080, {30, 1}, 90, &error);
  REQUIRE_MESSAGE(gen != nullptr, error);
  CHECK_FALSE(gen->hasOverlay());
  CHECK(gen->overlayError().empty());
  CHECK_FALSE(gen->pen(ofx::PenEvent::Down, 0, kW, kH, 100.0, 100.0));
}

TEST_CASE("terceiros: os overlays do openfx-misc desenham e recebem o mouse (etapa 9)") {
  const std::vector<std::filesystem::path> folders = thirdPartyFolders();
  if (folders.empty()) {
    MESSAGE("NAAR_THIRD_PARTY_OFX não definida; overlays de terceiros não testados");
    return;
  }
  constexpr int kW = 640;
  constexpr int kH = 360;
  ofx::Host host;
  int overlays = 0;
  int drawn = 0;
  int handled = 0;
  std::vector<std::string> failures;
  for (const std::filesystem::path& bin : ofx::findBinaries(folders)) {
    std::vector<ofx::PluginInfo> plugins;
    std::string error;
    if (!ofx::describeBinary(bin, &plugins, &error)) {
      continue;
    }
    for (const ofx::PluginInfo& p : plugins) {
      if (p.contexts.empty()) {
        continue;
      }
      const ofx::PluginInfo::Context& ctx = p.contexts[0];
      EffectRef e;
      e.slot = 1;
      e.pluginId = p.id;
      e.versionMajor = p.versionMajor;
      e.path = p.path;
      if (ctx.context == EffectHost::Context::General) {
        e.general = true;
        for (std::size_t k = 1; k < ctx.inputs.size(); ++k) {
          e.inputs.push_back({ctx.inputs[k].name, 0});
        }
      }
      auto ed = host.edit(e, ctx.context, kW, kH, {30, 1}, 30, &error);
      if (ed == nullptr || !ed->hasOverlay()) {
        // O overlay do NoOp pede os parâmetros do retângulo ("bottomLeft"),
        // que o NoOp não define: recusa conhecida do plugin.
        if (ed != nullptr && !ed->overlayError().empty() && p.id != "net.sf.openfx.NoOpPlugin") {
          failures.push_back(p.id + ": " + ed->overlayError());
        }
        continue;
      }
      ++overlays;
      CAPTURE(p.id);
      if (ofx::gl::info().available) {
        std::vector<std::uint8_t> rgba;
        if (!ed->drawOverlay(3, kW, kH, &rgba, &error)) {
          failures.push_back(p.id + ": " + error);
          continue;
        }
        bool any = false;
        for (std::size_t k = 3; k < rgba.size() && !any; k += 4) {
          any = rgba[k] != 0;
        }
        drawn += any ? 1 : 0;
      }
      // Um arrasto no meio do quadro: o plugin pode usar ou não, mas não falha.
      const double cx = kW / 2.0;
      const double cy = kH / 2.0;
      bool used = ed->pen(ofx::PenEvent::Down, 3, kW, kH, cx, cy);
      used = ed->pen(ofx::PenEvent::Motion, 3, kW, kH, cx + 20.0, cy + 10.0) || used;
      used = ed->pen(ofx::PenEvent::Up, 3, kW, kH, cx + 20.0, cy + 10.0) || used;
      handled += used ? 1 : 0;
      (void)ed->values();
    }
  }
  std::string list;
  for (const std::string& f : failures) {
    list += "\n  " + f;
  }
  MESSAGE(std::format("{} overlays, {} desenharam, {} usaram o arrasto; falhas:{}", overlays, drawn,
                      handled, list));
  CHECK(failures.empty());
  CHECK(overlays >= 10);
  if (ofx::gl::info().available) {
    CHECK(drawn >= overlays / 2);
  }
  CHECK(handled >= 1);
}

TEST_CASE("terceiros: padrões em coordenadas normalizadas viram pixels do quadro (etapa 9)") {
  if (thirdPartyFolders().empty()) {
    MESSAGE("NAAR_THIRD_PARTY_OFX não definida; padrões normalizados não testados");
    return;
  }
  // O "center" do Transform do openfx-misc tem padrão (0,5, 0,5) normalizado.
  ofx::PluginInfo transform;
  REQUIRE(findThirdParty("net.sf.openfx.TransformPlugin", &transform));
  EffectRef e;
  e.slot = 1;
  e.pluginId = transform.id;
  e.versionMajor = transform.versionMajor;
  e.path = transform.path;
  ofx::Host host;
  std::string error;
  auto ed = host.edit(e, EffectHost::Context::Filter, 640, 360, {30, 1}, 30, &error);
  REQUIRE_MESSAGE(ed != nullptr, error);
  const std::vector<ofx::ParamInfo> params = ed->params();
  const ofx::ParamInfo* center = findParam(params, "center");
  REQUIRE(center != nullptr);
  CHECK(center->defaults == std::vector<double>{320.0, 180.0});
  // O padrão não é valor mudado: nada a gravar.
  for (const video::ParamSetting& v : ed->values()) {
    CHECK(v.name != "center");
  }
}

// --- Isolamento (etapa 9) -----------------------------------------------------

namespace {

ofx::IsolationOptions isolation(std::uint32_t renderTimeoutMs = 10000) {
  ofx::IsolationOptions o;
  o.exe = std::filesystem::path(NAAR_OFXHOST_EXE_PATH);
  o.renderTimeoutMs = renderTimeoutMs;
  return o;
}

// Os naar-ofxhost.exe vivos abertos por este processo.
int ofxHostProcesses() {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  REQUIRE(snap != INVALID_HANDLE_VALUE);
  PROCESSENTRY32W e{};
  e.dwSize = sizeof(e);
  int n = 0;
  for (BOOL ok = Process32FirstW(snap, &e); ok != FALSE; ok = Process32NextW(snap, &e)) {
    if (e.th32ParentProcessID == GetCurrentProcessId() &&
        _wcsicmp(e.szExeFile, L"naar-ofxhost.exe") == 0) {
      HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, e.th32ProcessID);
      if (p != nullptr) {
        n += WaitForSingleObject(p, 0) == WAIT_TIMEOUT ? 1 : 0;
        CloseHandle(p);
      }
    }
  }
  CloseHandle(snap);
  return n;
}

// O processo isolado sai logo depois de largar a cadeia.
bool waitOfxHosts(int count) {
  for (int i = 0; i < 100; ++i) {
    if (ofxHostProcesses() == count) {
      return true;
    }
    Sleep(50);
  }
  return false;
}

EffectRef isolated(EffectRef e) {
  e.isolated = true;
  return e;
}

bool samePixels(const CpuImage& a, const CpuImage& b) {
  return a.width == b.width && a.height == b.height && a.pixels == b.pixels;
}

}  // namespace

TEST_CASE(
    "OFX isolado: os quatro contextos renderizam no naar-ofxhost.exe igual ao NAAR (etapa 9)") {
  ofx::Host host;
  host.setIsolation(isolation());
  REQUIRE(waitOfxHosts(0));

  // Cadeia com um filtro isolado e um no processo: a mesma imagem.
  EffectRef inv = test::ofxEffect(test::kOfxFilter);
  inv.params = {{"modo", {1.0}, ""}, {"valor", {0.125}, ""}};
  EffectRef bytes = test::ofxEffect(test::kOfxBytes);
  bytes.slot = 2;
  bytes.params = {{"valor", {0.75}, ""}};
  const CpuImage in = gradient(256, 128);
  CpuImage local;
  CpuImage remote;
  local.resize(256, 128);
  remote.resize(256, 128);
  {
    auto a = chain(host, EffectHost::Context::Filter, {inv, bytes}, 256, 128);
    REQUIRE(render(*a, 42, &in, nullptr, &local));
  }
  {
    auto b = chain(host, EffectHost::Context::Filter, {isolated(inv), bytes}, 256, 128);
    CHECK(ofxHostProcesses() == 1);
    REQUIRE(render(*b, 42, &in, nullptr, &remote));
    CHECK(samePixels(local, remote));
    // De novo, com outra imagem do mesmo tamanho: a memória fica.
    const CpuImage in2 = solid(256, 128, 0.25f, 0.5f, 1.0f, 1.0f);
    REQUIRE(render(*b, 43, &in2, nullptr, &remote));
    CHECK(test::readOfxMarks(remote, 16).frame == 43);
    b->purge();
  }
  CHECK(waitOfxHosts(0));

  // Gerador.
  EffectRef g = test::ofxEffect(test::kOfxGenerator);
  g.params = {{"cor", {1.0, 0.0, 0.5, 1.0}, ""}};
  local.resize(320, 180);
  remote.resize(320, 180);
  REQUIRE(render(*chain(host, EffectHost::Context::Generator, {g}, 320, 180), 3, nullptr, nullptr,
                 &local));
  REQUIRE(render(*chain(host, EffectHost::Context::Generator, {isolated(g)}, 320, 180), 3, nullptr,
                 nullptr, &remote));
  CHECK(samePixels(local, remote));

  // Transição.
  const CpuImage from = solid(320, 180, 1.0f, 0.0f, 0.0f, 1.0f);
  const CpuImage to = solid(320, 180, 0.0f, 0.0f, 1.0f, 1.0f);
  const EffectRef t = test::ofxEffect(test::kOfxTransition);
  REQUIRE(render(*chain(host, EffectHost::Context::Transition, {t}, 320, 180), 12, &from, &to,
                 &local, 0.3));
  REQUIRE(render(*chain(host, EffectHost::Context::Transition, {isolated(t)}, 320, 180), 12, &from,
                 &to, &remote, 0.3));
  CHECK(samePixels(local, remote));

  // Contexto geral com a Matte de outra trilha, de outro tamanho.
  EffectRef m = test::ofxEffect(test::kOfxMix);
  m.slot = 2;
  m.general = true;
  m.inputs = {{"Matte", 0}};
  m.params = {{"valor", {0.25}, ""}};
  const CpuImage matte = solid(160, 90, 0.0f, 0.0f, 1.0f, 1.0f);
  const video::EffectInputImage inputs[] = {{2, "Matte", &matte}};
  video::EffectChain::Frame frame;
  frame.time = 7;
  frame.curveTime = framesToFlicks(7, {30, 1});
  frame.inputs = inputs;
  std::string error;
  REQUIRE_MESSAGE(chain(host, EffectHost::Context::Filter, {m}, 320, 180)
                      ->render(frame, &from, nullptr, &local, &error),
                  error);
  REQUIRE_MESSAGE(chain(host, EffectHost::Context::Filter, {isolated(m)}, 320, 180)
                      ->render(frame, &from, nullptr, &remote, &error),
                  error);
  CHECK(samePixels(local, remote));
  CHECK(remote.row(90)[std::size_t{160} * 4 + 2] == doctest::Approx(0.25f));
  CHECK(waitOfxHosts(0));

  // Plugin que não está no binário: o processo isolado recusa e diz por quê.
  EffectHost::Setup s;
  EffectRef missing = isolated(test::ofxEffect("net.naar.ofxtest.nao-existe"));
  s.effects = std::span<const EffectRef>(&missing, 1);
  CHECK(host.create(s, &error) == nullptr);
  CHECK(error.find("net.naar.ofxtest.nao-existe") != std::string::npos);
  CHECK(waitOfxHosts(0));
}

TEST_CASE("OFX isolado: o editor e o overlay no naar-ofxhost.exe (etapa 9)") {
  ofx::Host host;
  host.setIsolation(isolation());
  EffectRef e = isolated(test::ofxEffect(test::kOfxFilter));
  e.params = {{"valor", {0.8}, ""}};
  std::string error;
  auto ed = host.edit(e, EffectHost::Context::Filter, 1920, 1080, {30, 1}, 100, &error);
  REQUIRE_MESSAGE(ed != nullptr, error);
  CHECK(ed->isolated());
  CHECK(ofxHostProcesses() == 1);
  CHECK(ed->width() == 1920);
  CHECK(ed->height() == 1080);
  std::vector<video::ParamSetting> v = ed->values();
  REQUIRE(v.size() == 1);
  CHECK(v[0].numbers == std::vector<double>{0.8});
  CHECK(ed->set({"modo", {1.0}, ""}, 0.0).size() == 2);
  v = ed->press("zerar", 0.0);
  const auto valor = std::find_if(v.begin(), v.end(),
                                  [](const video::ParamSetting& s) { return s.name == "valor"; });
  REQUIRE(valor != v.end());
  CHECK(valor->numbers == std::vector<double>{0.0});
  // Os parâmetros chegam como no editor do processo do NAAR.
  EffectRef same = e;
  same.isolated = false;
  auto local = host.edit(same, EffectHost::Context::Filter, 1920, 1080, {30, 1}, 100, &error);
  REQUIRE_MESSAGE(local != nullptr, error);
  local->set({"modo", {1.0}, ""}, 0.0);
  local->press("zerar", 0.0);
  const std::vector<ofx::ParamInfo> params = ed->params();
  CHECK(params == local->params());
  CHECK(params.size() >= 6);
  const ofx::ParamInfo* mode = findParam(params, "modo");
  REQUIRE(mode != nullptr);
  CHECK(mode->kind == ofx::ParamKind::Choice);
  CHECK(mode->options == std::vector<std::string>{"Copiar", "Inverter"});

  // O overlay: o mouse arrasta o centro do quadrado.
  constexpr int kW = 480;
  constexpr int kH = 270;
  REQUIRE_MESSAGE(ed->hasOverlay(), ed->overlayError());
  CHECK(ed->pen(ofx::PenEvent::Down, 0, kW, kH, 124.0, 76.0));
  CHECK(ed->pen(ofx::PenEvent::Motion, 0, kW, kH, 300.0, 200.0));
  CHECK(ed->overlayChanged());
  CHECK(ed->pen(ofx::PenEvent::Up, 0, kW, kH, 300.0, 200.0));
  bool moved = false;
  for (const video::ParamSetting& s : ed->values()) {
    if (s.name == "centro") {
      CHECK(s.numbers == std::vector<double>{300.0, 200.0});
      moved = true;
    }
  }
  CHECK(moved);
  std::vector<std::uint8_t> rgba;
  if (ofx::gl::info().available) {
    REQUIRE_MESSAGE(ed->drawOverlay(0, kW, kH, &rgba, &error), error);
    REQUIRE(rgba.size() == std::size_t{kW} * kH * 4);
    const std::uint8_t* c = overlayPixel(rgba, kW, 75, kH - 50);
    CHECK(c[1] == 255);
    CHECK(c[3] == 255);
  } else {
    CHECK_FALSE(ed->drawOverlay(0, kW, kH, &rgba, &error));
    CHECK(error.find("OpenGL") != std::string::npos);
  }
  CHECK(ed->lost().empty());
  ed.reset();
  CHECK(waitOfxHosts(0));
}

TEST_CASE("OFX isolado: o plugin que cai ou trava leva só o efeito; o NAAR segue (etapa 9)") {
  constexpr std::uint32_t kTimeoutMs = 1500;
  ofx::Host host;
  host.setIsolation(isolation(kTimeoutMs));
  const CpuImage in = gradient(320, 180);
  CpuImage out;
  out.resize(320, 180);
  video::EffectChain::Frame frame;
  std::string error;

  for (const int failure : {0, 1}) {
    CAPTURE(failure);
    EffectRef crash = isolated(test::ofxEffect(test::kOfxCrash));
    crash.params = {{"quadro", {3.0}, ""}, {"falha", {static_cast<double>(failure)}, ""}};
    auto c = chain(host, EffectHost::Context::Filter, {crash}, 320, 180);
    REQUIRE(ofxHostProcesses() == 1);
    // Antes do quadro 3 o plugin copia a entrada.
    for (int f = 0; f < 3; ++f) {
      REQUIRE(render(*c, f, &in, nullptr, &out));
      CHECK(test::readOfxMarks(out, 16).frame == f);
      CHECK(out.row(20)[std::size_t{100} * 4] == in.row(20)[std::size_t{100} * 4]);
    }
    frame.time = 3;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_FALSE(c->render(frame, &in, nullptr, &out, &error));
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(error.find(test::kOfxCrash) != std::string::npos);
    CAPTURE(error);
    if (failure == 0) {
      CHECK(error.find("caiu") != std::string::npos);
      CHECK(error.find("0xC0000005") != std::string::npos);
      CHECK(ms < kTimeoutMs);
    } else {
      CHECK(error.find("parou de responder") != std::string::npos);
      CHECK(ms >= kTimeoutMs - 50);
      CHECK(ms < kTimeoutMs + 5000);
    }
    // O processo acabou (o travado foi encerrado) e o efeito não volta.
    CHECK(waitOfxHosts(0));
    const std::string lost = error;
    frame.time = 1;
    CHECK_FALSE(c->render(frame, &in, nullptr, &out, &error));
    CHECK(error == lost);
  }

  // O NAAR continua: o mesmo plugin no processo, antes do quadro da falha, e
  // uma cadeia isolada nova.
  EffectRef ok = test::ofxEffect(test::kOfxCrash);
  ok.params = {{"quadro", {1000.0}, ""}};
  REQUIRE(render(*chain(host, EffectHost::Context::Filter, {ok}, 320, 180), 5, &in, nullptr, &out));
  REQUIRE(render(*chain(host, EffectHost::Context::Filter, {isolated(ok)}, 320, 180), 5, &in,
                 nullptr, &out));
  CHECK(test::readOfxMarks(out, 16).frame == 5);
  CHECK(waitOfxHosts(0));

  // Sem o naar-ofxhost.exe: a cadeia não abre e diz por quê.
  ofx::IsolationOptions none = isolation();
  none.exe = std::filesystem::path(NAAR_OFXHOST_EXE_PATH).parent_path() / "nao-existe.exe";
  ofx::Host missing;
  missing.setIsolation(none);
  EffectHost::Setup s;
  const EffectRef e = isolated(test::ofxEffect(test::kOfxFilter));
  s.effects = std::span<const EffectRef>(&e, 1);
  CHECK(missing.create(s, &error) == nullptr);
  CHECK(error.find("nao-existe.exe") != std::string::npos);
}
