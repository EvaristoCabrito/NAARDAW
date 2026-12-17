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
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plugins/plugin_types.h"

namespace naar::sandbox {

constexpr std::uint32_t kProtocolVersion = 1;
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

// Nomes dos objetos de uma instância isolada, derivados de uma base única.
inline std::wstring pipeName(const std::wstring& base) {
  return L"\\\\.\\pipe\\" + base;
}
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

class Writer {
 public:
  void u8(std::uint8_t v) { buf_.push_back(v); }
  void u32(std::uint32_t v) { raw(&v, sizeof(v)); }
  void i32(std::int32_t v) { raw(&v, sizeof(v)); }
  void u64(std::uint64_t v) { raw(&v, sizeof(v)); }
  void f32(float v) { raw(&v, sizeof(v)); }
  void f64(double v) { raw(&v, sizeof(v)); }
  void str(std::string_view s) {
    u32(static_cast<std::uint32_t>(s.size()));
    raw(s.data(), s.size());
  }
  void bytes(std::span<const std::uint8_t> b) {
    u32(static_cast<std::uint32_t>(b.size()));
    raw(b.data(), b.size());
  }
  const std::vector<std::uint8_t>& data() const { return buf_; }

 private:
  void raw(const void* p, std::size_t n) {
    const auto* b = static_cast<const std::uint8_t*>(p);
    buf_.insert(buf_.end(), b, b + n);
  }
  std::vector<std::uint8_t> buf_;
};

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> data) : data_(data) {}
  std::uint8_t u8() {
    std::uint8_t v = 0;
    raw(&v, 1);
    return v;
  }
  std::uint32_t u32() {
    std::uint32_t v = 0;
    raw(&v, sizeof(v));
    return v;
  }
  std::int32_t i32() {
    std::int32_t v = 0;
    raw(&v, sizeof(v));
    return v;
  }
  std::uint64_t u64() {
    std::uint64_t v = 0;
    raw(&v, sizeof(v));
    return v;
  }
  float f32() {
    float v = 0.0f;
    raw(&v, sizeof(v));
    return v;
  }
  double f64() {
    double v = 0.0;
    raw(&v, sizeof(v));
    return v;
  }
  std::string str() {
    const std::uint32_t n = u32();
    if (!ok_ || n > data_.size() - pos_) {
      ok_ = false;
      return {};
    }
    std::string s(reinterpret_cast<const char*>(data_.data() + pos_), n);  // NOLINT
    pos_ += n;
    return s;
  }
  std::vector<std::uint8_t> bytes() {
    const std::uint32_t n = u32();
    if (!ok_ || n > data_.size() - pos_) {
      ok_ = false;
      return {};
    }
    std::vector<std::uint8_t> b(data_.begin() + static_cast<std::ptrdiff_t>(pos_),
                                data_.begin() + static_cast<std::ptrdiff_t>(pos_ + n));
    pos_ += n;
    return b;
  }
  bool ok() const { return ok_; }

 private:
  void raw(void* p, std::size_t n) {
    if (!ok_ || n > data_.size() - pos_) {
      ok_ = false;
      std::memset(p, 0, n);
      return;
    }
    std::memcpy(p, data_.data() + pos_, n);
    pos_ += n;
  }
  std::span<const std::uint8_t> data_;
  std::size_t pos_ = 0;
  bool ok_ = true;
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
                                   (p.isBypass ? 4 : 0)));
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
    params.push_back(std::move(p));
  }
  return params;
}

}  // namespace naar::sandbox
