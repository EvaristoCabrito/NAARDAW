#pragma once

// Tipos comuns a todos os formatos de plugin (seção 6). O resto do programa
// só conhece estes tipos e IPluginInstance; nunca o formato.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "core/note_expression.h"

namespace naar::plugins {

// Ofx: efeitos de vídeo OpenFX (etapa 8). Só entram no cache de plugins; o
// áudio não os abre.
enum class PluginFormat : std::uint8_t { Vst3, Clap, Vst2, Lv2, Ofx };

const char* formatName(PluginFormat format) noexcept;
// Chave do formato nos arquivos (.naar, plugins.json): "vst3", "clap", "vst2", "lv2", "ofx".
const char* formatKey(PluginFormat format) noexcept;
bool parseFormatKey(std::string_view key, PluginFormat& out) noexcept;

enum class ProcessMode : std::uint8_t {
  Realtime,  // reprodução normal
  Offline,   // exportação: o grafo roda o mais rápido que a CPU permitir
};

// Uma entrada do cache de plugins (seção 6, "Varredura").
struct PluginDescription {
  PluginFormat format = PluginFormat::Vst3;
  std::string id;  // VST3: class ID em hexadecimal (32 dígitos); CLAP: id do plugin
  std::string name;
  std::string vendor;
  std::string version;
  std::string category;  // VST3: subcategorias, ex. "Instrument|Synth"; CLAP: features
  std::string path;      // módulo (pacote .vst3 ou arquivo .clap), UTF-8
  bool isInstrument = false;
  // -1 = ainda não conhecido (o moduleinfo.json não traz barramentos nem
  // editor; o valor é preenchido quando o plugin é carregado pela primeira vez).
  int mainInputChannels = -1;
  int mainOutputChannels = -1;
  int hasEditor = -1;
};

struct BusInfo {
  std::string name;
  int channels = 0;
  bool isMain = true;  // falso: sidechain/auxiliar
  bool active = true;
};

struct BusLayout {
  std::vector<BusInfo> inputs;
  std::vector<BusInfo> outputs;
};

struct ParamInfo {
  std::uint32_t id = 0;
  std::string name;
  std::string units;
  double defaultValue = 0.0;  // normalizado 0..1
  int stepCount = 0;          // 0 = contínuo
  bool automatable = true;
  bool readOnly = false;
  bool isBypass = false;
  // Aceita modulação por nota (CLAP_PARAM_IS_MODULATABLE_PER_NOTE_ID, etapa 9).
  bool polyphonic = false;
};

// Eventos de nota/MIDI com deslocamento em amostras dentro do bloco.
struct PluginEvent {
  // ChannelPressure: aftertouch do canal (value). PolyPressure: da nota data1.
  // NoteExpression (etapa 9): a expressão `expression` da nota noteId (tecla
  // data1), value na unidade dela (core/note_expression.h). ParamMod: a
  // modulação por nota do parâmetro `param`, value em -1..1 da faixa dele.
  enum class Type : std::uint8_t {
    NoteOn,
    NoteOff,
    ControlChange,
    PitchBend,
    ChannelPressure,
    PolyPressure,
    NoteExpression,
    ParamMod,
  };
  Type type = Type::NoteOn;
  std::uint8_t channel = 0;
  std::uint8_t data1 = 0;  // nota ou número do CC
  std::int32_t sampleOffset = 0;
  float value = 0.0f;  // velocidade, valor do CC ou pitch bend, normalizado
  std::int32_t noteId = -1;
  NoteExpression expression = NoteExpression::Tuning;
  std::uint32_t param = 0;
};

// Buffers de tamanho fixo, alocados fora da thread de áudio.
template <typename T>
struct FixedBuffer {
  T* data = nullptr;
  std::uint32_t count = 0;
  std::uint32_t capacity = 0;

  bool push(const T& v) noexcept {
    if (count == capacity) {
      return false;
    }
    data[count++] = v;
    return true;
  }
  void clear() noexcept { count = 0; }
};

struct ParamChange {
  std::uint32_t id = 0;
  std::int32_t sampleOffset = 0;
  double value = 0.0;  // normalizado 0..1
};

using EventBuffer = FixedBuffer<PluginEvent>;
using ParamChangeBuffer = FixedBuffer<ParamChange>;

struct TransportInfo {
  double sampleRate = 48000.0;
  bool playing = false;
  bool looping = false;
  double tempo = 120.0;
  int timeSigNumerator = 4;
  int timeSigDenominator = 4;
  std::int64_t samplePosition = 0;
  double ppqPosition = 0.0;
  double barStartPpq = 0.0;
  double loopStartPpq = 0.0;
  double loopEndPpq = 0.0;
};

// Um bloco de processamento: buffers planares de 32 bits.
struct ProcessBlock {
  const float* const* inputs = nullptr;  // barramento principal de entrada
  int numInputChannels = 0;
  float* const* outputs = nullptr;  // barramento principal de saída
  int numOutputChannels = 0;
  int numFrames = 0;
  const EventBuffer* inEvents = nullptr;
  EventBuffer* outEvents = nullptr;
  const ParamChangeBuffer* inParams = nullptr;
  ParamChangeBuffer* outParams = nullptr;
  const TransportInfo* transport = nullptr;
};

struct EditorSize {
  int width = 0;
  int height = 0;
};

}  // namespace naar::plugins
