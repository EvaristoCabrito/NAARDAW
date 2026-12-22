#pragma once

// Modelo do projeto (seção 4). Pertence à thread da interface. Os motores
// recebem cópias compiladas e nunca leem o modelo diretamente (seção 3).
//
// Todo tempo é Flicks (int64). Valores com operator== padrão: a comparação de
// dois projetos é exata (critérios de salvar/abrir e de desfazer da etapa 2).

#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/curve.h"
#include "core/note_expression.h"
#include "core/time.h"

namespace naar::model {

using Id = std::uint64_t;
inline constexpr Id kNoId = 0;

// Forma de uma curva de 0 a 1 e o valor dela (core/curve.h).
using naar::CurveShape;
using naar::curveValue;
const char* curveName(CurveShape shape) noexcept;
bool parseCurve(const char* name, CurveShape* out) noexcept;

struct Fade {
  Flicks length = 0;
  CurveShape curve = CurveShape::Linear;

  friend bool operator==(const Fade&, const Fade&) = default;
};

// Nota de um clip MIDI (etapa 5). O tempo conta da origem do conteúdo do clip
// (Clip::origin()), como a posição na fonte de um clip de áudio: aparar o
// começo do clip não move as notas.
// Ponto da expressão de uma nota (etapa 9): o valor vale do ponto até o
// próximo do mesmo tipo (degraus, como o MPE chega).
struct NoteExpressionPoint {
  Flicks time = 0;  // desde o início da nota
  NoteExpression kind = NoteExpression::Tuning;
  double value = 0.0;  // na unidade do tipo (core/note_expression.h)

  friend bool operator==(const NoteExpressionPoint&, const NoteExpressionPoint&) = default;
};

struct MidiNote {
  Id id = kNoId;
  Flicks start = 0;
  Flicks length = 0;
  int key = 60;        // 0..127
  int velocity = 100;  // 1..127
  int channel = 0;     // 0..15
  // Por tempo; os de um mesmo tempo, por tipo.
  std::vector<NoteExpressionPoint> expression{};

  Flicks end() const noexcept { return start + length; }
  friend bool operator==(const MidiNote&, const MidiNote&) = default;
};

// Bytes imutáveis compartilhados: copiar um projeto (desfazer, salvamento
// automático) não copia os estados dos plugins. Igualdade pelo conteúdo.
class Blob {
 public:
  Blob() = default;
  explicit Blob(std::vector<std::uint8_t> bytes)
      : data_(bytes.empty() ? nullptr
                            : std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes))) {
  }

  std::span<const std::uint8_t> bytes() const noexcept {
    return data_ ? std::span<const std::uint8_t>(*data_) : std::span<const std::uint8_t>();
  }
  std::size_t size() const noexcept { return data_ ? data_->size() : 0; }
  bool empty() const noexcept { return size() == 0; }

  friend bool operator==(const Blob& a, const Blob& b) noexcept {
    if (a.data_ == b.data_) {
      return true;
    }
    const auto x = a.bytes();
    const auto y = b.bytes();
    return std::equal(x.begin(), x.end(), y.begin(), y.end());
  }

 private:
  std::shared_ptr<const std::vector<std::uint8_t>> data_;
};

// Controlador MIDI externo ligado a um parâmetro do plugin (etapa 3). O CC
// chega com o tempo exato e vira mudança de parâmetro no mesmo bloco; não
// chega ao plugin como MIDI.
struct MidiControl {
  static constexpr int kAnyChannel = -1;
  int channel = kAnyChannel;  // -1 = qualquer canal; 0..15
  int controller = 0;         // número do CC, 0..127
  std::uint32_t param = 0;    // id do parâmetro no plugin

  friend bool operator==(const MidiControl&, const MidiControl&) = default;
};

// A expressão `source` de cada nota modula o parâmetro `param` (um que o
// plugin aceita por nota): depth -1..1 da faixa do parâmetro quando a
// expressão vai ao extremo.
struct PolyModulation {
  NoteExpression source = NoteExpression::Pressure;
  std::uint32_t param = 0;
  double depth = 0.5;

  friend bool operator==(const PolyModulation&, const PolyModulation&) = default;
};

struct PluginSlot {
  Id id = kNoId;
  std::string format = "vst3";
  std::string pluginId;  // VST3: class ID em hexadecimal; CLAP: id do plugin
  std::string name;
  std::string vendor;
  std::string path;  // módulo (UTF-8), para carregar sem varrer de novo
  Blob state;
  bool bypass = false;
  // Isolado em naar-plughost.exe (seção 6, "Isolamento"): marcado pelo usuário
  // ou porque o módulo está na lista de bloqueio.
  bool sandboxed = false;
  std::vector<MidiControl> midi;  // controladores MIDI mapeados
  // Modulação polifônica (etapa 9): a expressão de cada nota modula o
  // parâmetro só naquela nota.
  std::vector<PolyModulation> polyMods{};

  friend bool operator==(const PluginSlot&, const PluginSlot&) = default;
};

// Opacity e OfxParam (etapa 8): faixas de clips de vídeo (VideoProps).
enum class AutomationTargetKind : std::uint8_t { Volume, Pan, PluginParam, Opacity, OfxParam };

struct AutomationTarget {
  AutomationTargetKind kind = AutomationTargetKind::Volume;
  Id slot = kNoId;          // PluginParam: o slot da cadeia de inserts; OfxParam: o OfxSlot
  std::uint32_t param = 0;  // PluginParam: id do parâmetro; OfxParam: componente
  std::string name;         // OfxParam: nome do parâmetro

  friend bool operator==(const AutomationTarget&, const AutomationTarget&) = default;
};

// Off: a faixa não toca. Read: toca. Os outros gravam enquanto o transporte
// anda (etapa 5): Write sobrescreve do play ao stop; Touch só enquanto o
// controle está pego e volta à curva ao soltar; Latch fica no último valor
// depois de soltar, até o stop. Fora da gravação, os três tocam como Read.
enum class AutomationMode : std::uint8_t { Off, Read, Write, Touch, Latch };
const char* automationModeName(AutomationMode mode) noexcept;
bool parseAutomationMode(const char* name, AutomationMode* out) noexcept;

// Tempo, valor normalizado 0..1 e forma até o próximo ponto.
using AutomationPoint = naar::CurvePoint;

struct AutomationLane {
  Id id = kNoId;
  AutomationTarget target;
  AutomationMode mode = AutomationMode::Read;
  bool visible = true;
  std::vector<AutomationPoint> points;  // ordenados por tempo

  friend bool operator==(const AutomationLane&, const AutomationLane&) = default;
};

// Video: só em trilhas de vídeo (etapa 6); os outros, em trilhas de áudio.
// Generator (etapa 8): imagem de um plugin OFX gerador, sem mídia, numa
// trilha de vídeo.
enum class ClipKind : std::uint8_t { Audio, Midi, Video, Generator };
const char* clipKindName(ClipKind kind) noexcept;

// --- Vídeo (etapa 8, seções 7 e 8) ------------------------------------------------

// Modo de mistura de uma camada sobre as de baixo.
enum class BlendMode : std::uint8_t { Normal, Add, Multiply, Screen };
const char* blendModeName(BlendMode mode) noexcept;
bool parseBlendMode(const char* name, BlendMode* out) noexcept;

// Valor de um parâmetro OFX, pelo nome do parâmetro. Os numéricos (double,
// inteiro, escolha, booleano, cor, 2D e 3D) guardam um número por componente;
// texto e custom guardam o texto.
struct OfxParamValue {
  std::string name;
  std::vector<double> numbers;
  std::string text;

  friend bool operator==(const OfxParamValue&, const OfxParamValue&) = default;
};

// Entrada extra de um efeito no contexto geral do OFX (etapa 9): o clip OFX
// `clip` recebe a imagem da trilha de vídeo `track` no mesmo instante.
// kNoId (ou uma trilha que não existe mais): a entrada fica sem imagem.
struct OfxInput {
  std::string clip;
  Id track = kNoId;

  friend bool operator==(const OfxInput&, const OfxInput&) = default;
};

// Efeito, gerador ou transição OFX de um clip.
struct OfxSlot {
  Id id = kNoId;
  std::string pluginId;  // identificador OFX do plugin
  int versionMajor = 1;
  std::string name;
  std::string path;  // binário .ofx (UTF-8), para carregar sem varrer de novo
  bool bypass = false;
  std::vector<OfxParamValue> params;  // só os que o usuário mudou
  // Filtro no contexto geral (etapa 9): a imagem do clip vai para a entrada
  // principal; as outras entradas, para as trilhas ligadas.
  bool general = false;
  std::vector<OfxInput> inputs;
  // Roda num processo à parte (naar-ofxhost.exe, etapa 9): se o plugin cair
  // ou travar, só a camada fica sem o efeito.
  bool isolated = false;

  const OfxParamValue* param(const std::string& paramName) const noexcept;
  friend bool operator==(const OfxSlot&, const OfxSlot&) = default;
};

// Passagem do clip anterior da trilha para este, na sobreposição dos dois.
// Cut: este cobre o anterior desde o próprio início.
enum class TransitionKind : std::uint8_t { Cut, Dissolve, FadeToBlack, Ofx };
const char* transitionKindName(TransitionKind kind) noexcept;
bool parseTransitionKind(const char* name, TransitionKind* out) noexcept;

struct VideoTransition {
  TransitionKind kind = TransitionKind::Cut;
  OfxSlot plugin;  // Ofx: o plugin no contexto de transição

  friend bool operator==(const VideoTransition&, const VideoTransition&) = default;
};

// Propriedades de um clip de vídeo ou gerador (seção 4, VideoClip). Ordem na
// composição: efeitos OFX, recorte, transformação, opacidade, mistura.
struct VideoProps {
  double opacity = 1.0;  // 0..1
  // Deslocamento do centro da imagem a partir do centro do quadro, em pixels
  // do projeto (y para baixo).
  double x = 0.0;
  double y = 0.0;
  double scale = 1.0;     // 1: a imagem cabe inteira no quadro
  double rotation = 0.0;  // graus, sentido horário
  // Recorte de cada borda, em fração da imagem (0..1).
  double cropLeft = 0.0;
  double cropTop = 0.0;
  double cropRight = 0.0;
  double cropBottom = 0.0;
  BlendMode blend = BlendMode::Normal;
  std::vector<OfxSlot> effects;  // filtros, na ordem
  OfxSlot generator;             // Generator: o plugin
  VideoTransition transition;    // vinda do clip anterior da trilha
  // Opacidade e parâmetros OFX animados. Tempo a partir da origem do clip
  // (Clip::origin()): a automação anda com o clip.
  std::vector<AutomationLane> automation;

  friend bool operator==(const VideoProps&, const VideoProps&) = default;
};

struct Clip {
  Id id = kNoId;
  ClipKind kind = ClipKind::Audio;
  Id media = kNoId;  // Midi e Generator: kNoId
  int stream = 0;    // índice entre os fluxos do tipo do clip (áudio ou vídeo) no arquivo
  Flicks start = 0;
  Flicks length = 0;
  Flicks sourceOffset = 0;
  float gainDb = 0.0f;
  Fade fadeIn;
  Fade fadeOut;
  Id linkGroup = kNoId;         // clips do mesmo grupo se movem e se cortam juntos
  std::vector<MidiNote> notes;  // Midi: ordenadas por início (e tecla)
  VideoProps video;             // Video e Generator

  Flicks end() const noexcept { return start + length; }
  // Instante da timeline onde fica o tempo 0 do conteúdo (pode ser negativo).
  Flicks origin() const noexcept { return start - sourceOffset; }
  friend bool operator==(const Clip&, const Clip&) = default;
};

struct Send {
  Id id = kNoId;
  Id target = kNoId;  // trilha do tipo Bus
  float levelDb = 0.0f;
  bool preFader = false;

  friend bool operator==(const Send&, const Send&) = default;
};

enum class TrackKind : std::uint8_t { Audio, Video, Bus, Master };
const char* trackKindName(TrackKind kind) noexcept;

// Entrada de gravação de uma trilha de áudio (etapa 5).
enum class InputKind : std::uint8_t {
  None,
  Audio,  // canais da entrada do dispositivo
  Midi,   // teclado do computador e MIDI externo, para o instrumento da trilha
};
const char* inputKindName(InputKind kind) noexcept;

struct TrackInput {
  InputKind kind = InputKind::None;
  int channel = 0;      // Audio: primeiro canal da entrada (0..)
  bool stereo = false;  // Audio: channel e channel + 1

  friend bool operator==(const TrackInput&, const TrackInput&) = default;
};

struct Track {
  Id id = kNoId;
  TrackKind kind = TrackKind::Audio;
  std::string name;
  std::vector<Clip> clips;  // ordenados por início
  std::vector<PluginSlot> inserts;
  float volumeDb = 0.0f;
  float pan = 0.0f;  // -1 (esquerda) .. 1 (direita)
  bool mute = false;
  bool solo = false;
  Id output = kNoId;  // kNoId = master
  std::vector<Send> sends;
  std::vector<AutomationLane> automation;
  TrackInput input;
  bool armed = false;    // grava ao gravar
  bool monitor = false;  // a entrada passa pela trilha (com a latência informada)

  friend bool operator==(const Track&, const Track&) = default;
};

struct MediaStream {
  enum class Kind : std::uint8_t { Audio, Video };
  Kind kind = Kind::Audio;
  int index = 0;       // índice do fluxo no arquivo
  int sampleRate = 0;  // áudio
  int channels = 0;
  Flicks duration = 0;
  int width = 0;  // vídeo (0 em fluxos lidos de projetos do formato 3)
  int height = 0;
  Rational frameRate{0, 1};

  friend bool operator==(const MediaStream&, const MediaStream&) = default;
};

struct Media {
  Id id = kNoId;
  std::string path;  // absoluto em memória; relativo ao projeto no arquivo
  std::uint64_t fileSize = 0;
  std::uint64_t fileTime = 0;   // 100 ns desde 1601
  std::uint64_t quickHash = 0;  // tamanho + data + 64 KB iniciais
  std::vector<MediaStream> streams;
  Flicks duration = 0;
  std::string proxyPath;

  // n-ésimo fluxo de áudio, ou nullptr.
  const MediaStream* audioStream(int n) const noexcept;
  // n-ésimo fluxo de vídeo, ou nullptr.
  const MediaStream* videoStream(int n) const noexcept;
  // Fluxo do clip (de áudio ou de vídeo, pelo tipo), ou nullptr.
  const MediaStream* clipStream(const Clip& c) const noexcept;
  friend bool operator==(const Media&, const Media&) = default;
};

// Mapa de andamento: segmentos de andamento e compasso constantes.
struct TempoPoint {
  Flicks time = 0;
  double bpm = 120.0;
  int numerator = 4;
  int denominator = 4;

  friend bool operator==(const TempoPoint&, const TempoPoint&) = default;
};

struct TempoMap {
  std::vector<TempoPoint> points{TempoPoint{}};  // sempre há um ponto em 0

  const TempoPoint& at(Flicks time) const noexcept;
  // Semínimas (quartos) desde o início. Para a interface e o ProcessContext.
  double quartersAt(Flicks time) const noexcept;
  Flicks timeAtQuarters(double quarters) const noexcept;
  // Início (em semínimas) do compasso que contém `time`, e o número do compasso (0..).
  double barStartQuarters(Flicks time, std::int64_t* barIndex = nullptr) const noexcept;
  Flicks barStart(std::int64_t bar) const noexcept;

  friend bool operator==(const TempoMap&, const TempoMap&) = default;
};

// O instante que fica na mesma posição musical (semínimas) quando o mapa
// `from` vira `to`. Erro de no máximo 1 flick (a conta passa por semínimas
// em double).
Flicks remapTime(const TempoMap& from, const TempoMap& to, Flicks time) noexcept;

struct ProjectSettings {
  int sampleRate = 48000;
  Rational frameRate{30, 1};
  int width = 1920;
  int height = 1080;
  TempoMap tempo;

  friend bool operator==(const ProjectSettings&, const ProjectSettings&) = default;
};

struct Project {
  // 2: controladores MIDI nos slots de plugin ("midi"; etapa 3, D-052).
  // 3: clips MIDI, entrada e armar das trilhas, modos de gravação da
  //    automação (etapa 5).
  // 4: clips de vídeo; fluxos de vídeo com tamanho e taxa de quadros (etapa 6).
  // 5: propriedades de vídeo dos clips (composição, OFX, transição, automação)
  //    e clips geradores (etapa 8).
  static constexpr int kFormat = 6;

  ProjectSettings settings;
  std::vector<Media> media;
  std::vector<Track> tracks;  // ordem da tela
  Track master;
  Id nextId = 1;

  Id newId() noexcept { return nextId++; }

  Track* findTrack(Id id) noexcept;
  const Track* findTrack(Id id) const noexcept;
  // Índice em `tracks`, ou -1 (também para o master).
  int trackIndex(Id id) const noexcept;
  Media* findMedia(Id id) noexcept;
  const Media* findMedia(Id id) const noexcept;
  // Trilha e posição de um clip.
  bool findClip(Id clipId, Id* trackId, std::size_t* index) const noexcept;
  const Clip* clip(Id clipId) const noexcept;
  Flicks endTime() const noexcept;

  friend bool operator==(const Project&, const Project&) = default;
};

// Projeto vazio: master, nenhuma trilha.
Project makeEmptyProject();

// --- Lei do fader -----------------------------------------------------------
inline constexpr float kMinVolumeDb = -96.0f;  // abaixo disso: silêncio
inline constexpr float kMaxVolumeDb = 6.0f;

float dbToGain(float db) noexcept;  // <= kMinVolumeDb -> 0
float gainToDb(float gain) noexcept;
// Normalizado 0..1 (automação e fader) <-> dB. 0 = silêncio, 1 = +6 dB.
float volumeToNormalized(float db) noexcept;
float normalizedToVolume(double normalized) noexcept;
// Pan -1..1 <-> 0..1.
inline double panToNormalized(float pan) noexcept {
  return (static_cast<double>(pan) + 1.0) / 2.0;
}
inline float normalizedToPan(double normalized) noexcept {
  return static_cast<float>(normalized * 2.0 - 1.0);
}
// Pan de potência constante (-3 dB no centro).
void panGains(float pan, float* left, float* right) noexcept;

// Ganho de um fade em `t` dentro dele (0 = começo do fade).
double fadeInGain(const Fade& fade, Flicks t) noexcept;
double fadeOutGain(const Fade& fade, Flicks remaining) noexcept;

// Valor de uma faixa de automação em `time` (pontos ordenados).
double automationValue(const AutomationLane& lane, Flicks time) noexcept;
double automationValue(std::span<const AutomationPoint> points, Flicks time) noexcept;

// Gravação de automação: `recorded` (ordenados, dentro de [from, to])
// substitui a curva antiga entre from e to. Antes de from e depois de
// to + glide a curva antiga fica igual; em from a curva antiga vai até o
// primeiro valor gravado (degrau) e de to a to + glide ela volta em rampa.
std::vector<AutomationPoint> overwriteAutomation(std::span<const AutomationPoint> old, Flicks from,
                                                 Flicks to,
                                                 std::span<const AutomationPoint> recorded,
                                                 Flicks glide);
// Tira os pontos que uma reta entre os vizinhos já dá (diferença <= tolerance).
std::vector<AutomationPoint> thinAutomation(std::span<const AutomationPoint> points,
                                            double tolerance);

}  // namespace naar::model
