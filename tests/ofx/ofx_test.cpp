// Host OFX (etapa 8, seção 8) com o naar-ofx-test: descrição, parâmetros,
// os três contextos, conversão de profundidade, cadeias, escala de
// renderização, edição (InstanceChanged) e renderização em várias threads.

#include <doctest/doctest.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <thread>
#include <vector>

#include "ofx/host.h"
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

TEST_CASE("OFX: o naar-ofx-test descreve os quatro plugins com os parâmetros") {
  std::vector<ofx::PluginInfo> all;
  std::string error;
  REQUIRE_MESSAGE(ofx::describeBinary(test::ofxTestBinary(), &all, &error), error);
  REQUIRE(all.size() == 4);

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
        static std::vector<EffectRef> keep;
        keep = {e};
        EffectHost::Setup s;
        s.context = ctx.context;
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
    const bool known = f.starts_with("net.sf.openfx.PIK ") ||
                       f.starts_with("com.genarts:OpenGLSamplePlugin ") ||
                       f.starts_with("net.sf.openfx:PropertyTestPlugin ");
    CHECK(known);
  }
}
