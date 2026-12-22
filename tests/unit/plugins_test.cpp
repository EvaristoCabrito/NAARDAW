// Testes de plugins/ e scanner/ que não carregam nenhum plugin.

#include <doctest/doctest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "plugins/guarded_call.h"
#include "plugins/vst3/vst3_param_changes.h"
#include "scanner/plugin_cache.h"

using namespace naar;
using plugins::PluginDescription;

TEST_CASE("guarded_call: devolve o código da exceção estruturada") {
  std::uint32_t code = 0;
  int calls = 0;
  CHECK(plugins::guarded([&] { ++calls; }, &code));
  CHECK(calls == 1);
  CHECK(code == 0);

  CHECK_FALSE(plugins::guarded(
      [] {
        volatile int* invalid = nullptr;
        *invalid = 1;
      },
      &code));
  CHECK(code == 0xC0000005u);

  CHECK_FALSE(plugins::guarded(
      [] {
        volatile int zero = 0;
        volatile int x = 1 / zero;
        (void)x;
      },
      &code));
  CHECK(code == 0xC0000094u);  // divisão inteira por zero
}

TEST_CASE("FixedParameterChanges: filas, ordem dos pontos e limites") {
  plugins::vst3::FixedParameterChanges changes;
  changes.setCapacity(8);
  CHECK(changes.getParameterCount() == 0);

  CHECK(changes.add(1000, 64, 0.5));
  CHECK(changes.add(1000, 10, 0.1));   // entra antes
  CHECK(changes.add(1000, 64, 0.75));  // mesmo deslocamento: substitui
  CHECK(changes.add(7, 0, 1.0));
  REQUIRE(changes.getParameterCount() == 2);

  Steinberg::Vst::IParamValueQueue* q = changes.getParameterData(0);
  REQUIRE(q != nullptr);
  CHECK(q->getParameterId() == 1000);
  REQUIRE(q->getPointCount() == 2);
  Steinberg::int32 offset = 0;
  Steinberg::Vst::ParamValue value = 0.0;
  q->getPoint(0, offset, value);
  CHECK(offset == 10);
  CHECK(value == 0.1);
  q->getPoint(1, offset, value);
  CHECK(offset == 64);
  CHECK(value == 0.75);
  CHECK(changes.getParameterData(1)->getParameterId() == 7);
  CHECK(changes.getParameterData(2) == nullptr);

  // Mais filas que a capacidade: recusa sem alocar.
  for (Steinberg::Vst::ParamID id = 100; id < 106; ++id) {
    CHECK(changes.add(id, 0, 0.0));
  }
  CHECK(changes.getParameterCount() == 8);
  CHECK_FALSE(changes.add(999, 0, 0.0));

  // Fila cheia: o último ponto recebe o valor novo.
  changes.clear();
  CHECK(changes.getParameterCount() == 0);
  for (int i = 0; i < 70; ++i) {
    CHECK(changes.add(5, i, i / 100.0));
  }
  q = changes.getParameterData(0);
  CHECK(q->getPointCount() == plugins::vst3::FixedParamValueQueue::kMaxPoints);
  q->getPoint(q->getPointCount() - 1, offset, value);
  CHECK(offset == 69);

  // Depois de clear(), o mesmo id volta a ter fila própria.
  changes.clear();
  CHECK(changes.add(1000, 3, 0.3));
  CHECK(changes.getParameterCount() == 1);
  CHECK(changes.getParameterData(0)->getPointCount() == 1);
}

namespace {

PluginDescription sample(const std::string& name) {
  PluginDescription d;
  d.id = "4E41415254500001504F524300000001";
  d.name = name;
  d.vendor = "NAAR testes";
  d.version = "1.0.0";
  d.category = "Instrument|Synth";
  d.path = "C:\\Program Files\\Common Files\\VST3\\ção.vst3";
  d.isInstrument = true;
  d.mainInputChannels = 2;
  d.mainOutputChannels = 2;
  d.hasEditor = 1;
  return d;
}

}  // namespace

TEST_CASE("plugin_cache: ida e volta pelo JSON") {
  scanner::PluginCache cache;
  scanner::ModuleEntry ok;
  ok.path = "C:\\VST3\\a.vst3";
  ok.size = 123456789012ull;
  ok.writeTime = 133000000000000000ull;
  ok.source = "moduleinfo";
  ok.plugins = {sample("Sintetizador \"A\""), sample("B")};
  cache.put(ok);
  scanner::ModuleEntry blocked;
  blocked.path = "C:\\VST3\\b.vst3";
  blocked.status = scanner::ModuleStatus::Blocked;
  blocked.reason = "travou (15 s)";
  blocked.source = "scan";
  cache.put(blocked);
  cache.put(ok);  // mesmo caminho: substitui
  REQUIRE(cache.modules.size() == 2);

  scanner::PluginCache back;
  REQUIRE(scanner::parseCache(scanner::serializeCache(cache), back));
  REQUIRE(back.modules.size() == 2);
  const scanner::ModuleEntry* a = back.find("C:\\VST3\\a.vst3");
  REQUIRE(a != nullptr);
  CHECK(a->size == ok.size);
  CHECK(a->writeTime == ok.writeTime);
  CHECK(a->status == scanner::ModuleStatus::Ok);
  REQUIRE(a->plugins.size() == 2);
  CHECK(a->plugins[0].name == "Sintetizador \"A\"");
  CHECK(a->plugins[0].path == ok.plugins[0].path);
  CHECK(a->plugins[0].isInstrument);
  CHECK(a->plugins[0].mainOutputChannels == 2);
  CHECK(a->plugins[0].hasEditor == 1);
  const scanner::ModuleEntry* b = back.find("C:\\VST3\\b.vst3");
  REQUIRE(b != nullptr);
  CHECK(b->status == scanner::ModuleStatus::Blocked);
  CHECK(b->reason == "travou (15 s)");

  back.remove("C:\\VST3\\b.vst3");
  CHECK(back.find("C:\\VST3\\b.vst3") == nullptr);

  scanner::PluginCache junk;
  // Formato 1 (antes do contexto geral do OFX), 2 (antes da ponte de 32 bits)
  // e um formato futuro: varre de novo.
  CHECK_FALSE(scanner::parseCache("{\"format\": 1, \"modules\": []}", junk));
  CHECK_FALSE(scanner::parseCache("{\"format\": 2, \"modules\": []}", junk));
  CHECK_FALSE(scanner::parseCache("{\"format\": 4, \"modules\": []}", junk));
  CHECK_FALSE(scanner::parseCache("[", junk));
}

TEST_CASE("plugin_cache: saída do naar-scan") {
  std::vector<PluginDescription> list = {sample("X")};
  std::vector<PluginDescription> back;
  std::string error;
  REQUIRE(scanner::parseDescriptions(scanner::serializeDescriptions(list, ""), back, &error));
  REQUIRE(back.size() == 1);
  CHECK(back[0].name == "X");
  CHECK(error.empty());
  REQUIRE(scanner::parseDescriptions(scanner::serializeDescriptions({}, "caiu"), back, &error));
  CHECK(back.empty());
  CHECK(error == "caiu");
}

TEST_CASE("plugin_cache: moduleinfo.json sem carregar a DLL") {
  // Formato do VST3 SDK 3.7+, com comentário e vírgula sobrando (o SDK aceita).
  const char* json = R"({
    // gerado pelo moduleinfotool
    "Name": "exemplo",
    "Version": "1.2.3",
    "Factory Info": { "Vendor": "Fabricante", "URL": "", "E-Mail": "", "Flags": {} },
    "Classes": [
      { "CID": "ABCDEF0123456789ABCDEF0123456789", "Category": "Audio Module Class",
        "Name": "Efeito", "Vendor": "", "Version": "2.0",
        "Sub Categories": ["Fx", "Delay"], },
      { "CID": "11111111111111111111111111111111", "Category": "Component Controller Class",
        "Name": "Efeito Controller" },
      { "CID": "22222222222222222222222222222222", "Category": "Audio Module Class",
        "Name": "Sinte", "Vendor": "Outro", "Sub Categories": ["Instrument", "Synth"] },
    ],
  })";
  std::vector<PluginDescription> out;
  REQUIRE(scanner::parseModuleInfo(json, "C:\\VST3\\exemplo.vst3", out));
  REQUIRE(out.size() == 2);
  CHECK(out[0].id == "ABCDEF0123456789ABCDEF0123456789");
  CHECK(out[0].name == "Efeito");
  CHECK(out[0].vendor == "Fabricante");  // vazio: usa o da fábrica
  CHECK(out[0].category == "Fx|Delay");
  CHECK_FALSE(out[0].isInstrument);
  CHECK(out[0].path == "C:\\VST3\\exemplo.vst3");
  CHECK(out[1].vendor == "Outro");
  CHECK(out[1].isInstrument);
  CHECK(out[1].mainOutputChannels == -1);  // só se sabe ao carregar

  CHECK_FALSE(scanner::parseModuleInfo("{}", "x", out));
}
