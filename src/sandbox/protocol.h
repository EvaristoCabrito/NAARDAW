#pragma once

// Protocolo entre o NAAR e o naar-plughost.exe (seção 6, "Isolamento").
//
// - Controle: um pipe com nome, pedido e resposta, cada um com cabeçalho
//   {código, tamanho} e o corpo serializado por Writer/Reader. Só na thread da
//   interface do NAAR e na thread principal do plughost.
// - Áudio: uma área de memória compartilhada (AudioShared) e dois eventos do
//   Windows: "go" (NAAR -> plughost, bloco pronto) e "done" (plughost -> NAAR,
//   bloco processado). request/answered numeram os blocos: uma resposta
//   atrasada de um bloco antigo não é confundida com a do bloco atual.
//
// Os dois executáveis são compilados juntos, com os mesmos cabeçalhos: os tipos
// de plugins/plugin_types.h vão direto para a memória compartilhada.

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

#include "plugins/plugin_types.h"
#include "sandbox/child_process.h"
#include "sandbox/wire.h"

namespace naar::sandbox {

// 2 (etapa 9): PluginEvent com expressão e ParamMod; ParamInfo::polyphonic.
constexpr std::uint32_t kProtocolVersion = 2;
constexpr int kMaxChannels = 2;
constexpr int kMaxBlock = 8192;
constexpr std::uint32_t kMaxEvents = 1024;
constexpr std::uint32_t kMaxParamChanges = 4096;
// Corpo máximo de uma mensagem de controle (estados grandes de samplers).
constexpr std::uint32_t kMaxMessage = 512u * 1024u * 1024u;

static_assert(std::is_trivially_copyable_v<plugins::PluginEvent>);
static_assert(std::is_trivially_copyable_v<plugins::ParamChange>);
static_assert(std::is_trivially_copyable_v<plugins::TransportInfo>);

struct AudioShared {
  // NAAR -> plughost, antes de "go".
  alignas(64) std::uint64_t request;
  std::uint32_t frames;
  std::uint32_t numInputs;
  std::uint32_t numOutputs;
  std::uint32_t hasTransport;
  plugins::TransportInfo transport;
  std::uint32_t inEventCount;
  std::uint32_t inParamCount;
  plugins::PluginEvent inEvents[kMaxEvents];
  plugins::ParamChange inParams[kMaxParamChanges];
  // plughost -> NAAR, antes de "done".
  alignas(64) std::uint64_t answered;
  std::uint32_t crashCode;  // o plugin falhou dentro do plughost (exceção capturada)
  std::uint32_t outEventCount;
  std::uint32_t outParamCount;
  plugins::PluginEvent outEvents[kMaxEvents];
  plugins::ParamChange outParams[kMaxParamChanges];
  alignas(64) float input[kMaxChannels][kMaxBlock];
  float output[kMaxChannels][kMaxBlock];
};

// Ponte de 32 bits (etapa 9): o naar-plughost32.exe mapeia a mesma memória.
// Os tipos não têm ponteiros nem size_t, e o MSVC alinha double e int64 em 8
// bytes nas duas arquiteturas; estes valores travam o leiaute igual.
// __builtin_offsetof: o offsetof do MSVC não é constante para o clang-tidy.
static_assert(sizeof(plugins::PluginEvent) == 24);
static_assert(sizeof(plugins::ParamChange) == 16);
static_assert(sizeof(plugins::TransportInfo) == 72);
static_assert(__builtin_offsetof(AudioShared, transport) == 24);
static_assert(__builtin_offsetof(AudioShared, answered) == 90240);
static_assert(__builtin_offsetof(AudioShared, outParams) == 114840);
static_assert(__builtin_offsetof(AudioShared, input) == 180416);
static_assert(sizeof(AudioShared) == 311488);

// Nomes dos objetos de uma instância isolada, derivados de uma base única.
inline std::wstring sharedName(const std::wstring& base) {
  return L"Local\\" + base + L"-audio";
}
inline std::wstring goName(const std::wstring& base) {
  return L"Local\\" + base + L"-go";
}
inline std::wstring doneName(const std::wstring& base) {
  return L"Local\\" + base + L"-done";
}

enum class Op : std::uint32_t {
  Hello = 1,
  Load,
  Prepare,
  Release,
  Reset,
  SetParam,
  ParamText,
  ParamInfos,
  Idle,
  SaveState,
  LoadState,
  OpenEditor,
  CloseEditor,
  SetEditorScale,
  Quit,
};

enum class Status : std::uint32_t { Ok = 0, Failed = 1, Crashed = 2 };

// Avisos do plugin acumulados entre dois Idle.
enum Notify : std::uint32_t {
  kNotifyLatency = 1u << 0,
  kNotifyParameters = 1u << 1,
  kNotifyBuses = 1u << 2,
  kNotifyRestart = 1u << 3,
};

struct MessageHeader {
  std::uint32_t code;  // Op no pedido, Status na resposta
  std::uint32_t size;  // bytes do corpo
};

// --- Tipos do plugin no protocolo ---------------------------------------------

inline void write(Writer& w, const plugins::PluginDescription& d) {
  w.u8(static_cast<std::uint8_t>(d.format));
  w.str(d.id);
  w.str(d.name);
  w.str(d.vendor);
  w.str(d.version);
  w.str(d.category);
  w.str(d.path);
  w.u8(d.isInstrument ? 1 : 0);
  w.i32(d.mainInputChannels);
  w.i32(d.mainOutputChannels);
  w.i32(d.hasEditor);
}

inline plugins::PluginDescription readDescription(Reader& r) {
  plugins::PluginDescription d;
  d.format = static_cast<plugins::PluginFormat>(r.u8());
  d.id = r.str();
  d.name = r.str();
  d.vendor = r.str();
  d.version = r.str();
  d.category = r.str();
  d.path = r.str();
  d.isInstrument = r.u8() != 0;
  d.mainInputChannels = r.i32();
  d.mainOutputChannels = r.i32();
  d.hasEditor = r.i32();
  return d;
}

inline void write(Writer& w, const plugins::BusLayout& layout) {
  for (const auto* list : {&layout.inputs, &layout.outputs}) {
    w.u32(static_cast<std::uint32_t>(list->size()));
    for (const plugins::BusInfo& b : *list) {
      w.str(b.name);
      w.i32(b.channels);
      w.u8(b.isMain ? 1 : 0);
      w.u8(b.active ? 1 : 0);
    }
  }
}

inline plugins::BusLayout readLayout(Reader& r) {
  plugins::BusLayout layout;
  for (auto* list : {&layout.inputs, &layout.outputs}) {
    const std::uint32_t n = r.u32();
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
      plugins::BusInfo b;
      b.name = r.str();
      b.channels = r.i32();
      b.isMain = r.u8() != 0;
      b.active = r.u8() != 0;
      list->push_back(std::move(b));
    }
  }
  return layout;
}

inline void write(Writer& w, const std::vector<plugins::ParamInfo>& params) {
  w.u32(static_cast<std::uint32_t>(params.size()));
  for (const plugins::ParamInfo& p : params) {
    w.u32(p.id);
    w.str(p.name);
    w.str(p.units);
    w.f64(p.defaultValue);
    w.i32(p.stepCount);
    w.u8(static_cast<std::uint8_t>((p.automatable ? 1 : 0) | (p.readOnly ? 2 : 0) |
                                   (p.isBypass ? 4 : 0) | (p.polyphonic ? 8 : 0)));
  }
}

inline std::vector<plugins::ParamInfo> readParams(Reader& r) {
  std::vector<plugins::ParamInfo> params;
  const std::uint32_t n = r.u32();
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    plugins::ParamInfo p;
    p.id = r.u32();
    p.name = r.str();
    p.units = r.str();
    p.defaultValue = r.f64();
    p.stepCount = r.i32();
    const std::uint8_t flags = r.u8();
    p.automatable = (flags & 1) != 0;
    p.readOnly = (flags & 2) != 0;
    p.isBypass = (flags & 4) != 0;
    p.polyphonic = (flags & 8) != 0;
    params.push_back(std::move(p));
  }
  return params;
}

}  // namespace naar::sandbox
