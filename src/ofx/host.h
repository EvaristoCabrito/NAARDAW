#pragma once

// Host OFX do NAAR (seção 8). O vídeo pede cadeias de efeitos pelo
// video::EffectHost; o inspetor abre um Editor para mudar parâmetros como o
// usuário (o plugin recebe InstanceChanged e pode mudar outros); o naar-scan
// descreve os binários com describeBinary e guarda o resultado no cache.
//
// Um plugin OFX que cai ou trava derruba o app, a não ser que o efeito esteja
// isolado (EffectRef::isolated, etapa 9): aí ele roda no naar-ofxhost.exe
// (ofx/isolated.h).

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/mutex.h"
#include "core/time.h"
#include "video/effects.h"

namespace naar::ofx {

class Binary;
class Instance;
class IsolatedEditor;
class Overlay;

// Evento do mouse num overlay.
enum class PenEvent : std::uint8_t { Down, Motion, Up };

enum class ParamKind : std::uint8_t {
  Integer,
  Double,
  Boolean,
  Choice,
  Rgba,
  Rgb,
  Double2D,
  Integer2D,
  Double3D,
  Integer3D,
  String,
  Custom,
  PushButton,
  Group,
  Page,
  StrChoice,  // OpenFX 1.5: escolha pelo texto
};
const char* paramKindName(ParamKind kind);
bool parseParamKind(const std::string& name, ParamKind* kind);

// Um parâmetro como o controle genérico precisa.
struct ParamInfo {
  std::string name;
  std::string label;
  std::string hint;
  std::string parent;  // grupo
  ParamKind kind = ParamKind::Double;
  int dimension = 0;
  bool secret = false;
  bool enabled = true;
  bool animates = false;
  std::vector<double> defaults;
  std::string defaultText;
  // Faixa de cada componente: o controle e a automação (0..1) variam nela.
  std::vector<double> low;
  std::vector<double> high;
  bool integer = false;
  std::vector<std::string> options;       // escolha (rótulos)
  std::vector<std::string> optionValues;  // StrChoice: o valor (texto) de cada opção
  std::vector<std::string> dimensionLabels;
  int digits = 2;
  bool multiline = false;  // texto

  // 0..1 da automação -> valor do componente, e o inverso.
  double fromUnit(int component, double unit) const;
  double toUnit(int component, double value) const;

  friend bool operator==(const ParamInfo&, const ParamInfo&) = default;
};

// Entrada de imagem de um efeito no contexto geral.
struct InputInfo {
  std::string name;
  std::string label;
  bool optional = false;
  bool mask = false;
  friend bool operator==(const InputInfo&, const InputInfo&) = default;
};

struct PluginInfo {
  std::string id;
  int versionMajor = 1;
  int versionMinor = 0;
  std::string label;
  std::string grouping;
  std::string description;
  std::string path;  // binário .ofx (UTF-8)
  struct Context {
    video::EffectHost::Context context = video::EffectHost::Context::Filter;
    std::vector<ParamInfo> params;
    // Geral: as entradas, na ordem do plugin. A primeira é a principal (a
    // imagem da cadeia); as outras vêm de trilhas (mainInput()).
    std::vector<InputInfo> inputs;
    friend bool operator==(const Context&, const Context&) = default;
  };
  std::vector<Context> contexts;  // os que o NAAR usa: filtro, gerador, transição e geral

  const Context* find(video::EffectHost::Context context) const;
  friend bool operator==(const PluginInfo&, const PluginInfo&) = default;
};

// Pastas de plugins: %CommonProgramFiles%\OFX\Plugins e as do OFX_PLUGIN_PATH.
std::vector<std::filesystem::path> pluginFolders();
// Os binários Contents\Win64\*.ofx dos *.ofx.bundle dentro das pastas.
std::vector<std::filesystem::path> findBinaries(std::span<const std::filesystem::path> folders);
// Load, Describe e DescribeInContext de cada plugin do binário (o naar-scan
// chama num processo à parte). false e *error se o binário não abriu.
bool describeBinary(const std::filesystem::path& file, std::vector<PluginInfo>* plugins,
                    std::string* error);

// Efeitos isolados: o executável e o limite de uma renderização.
struct IsolationOptions {
  std::filesystem::path exe;              // naar-ofxhost.exe
  std::uint32_t renderTimeoutMs = 10000;  // mais que isso: o efeito travou
};

// Instância para editar parâmetros fora da renderização (no processo
// isolado, se o efeito for isolado).
class Editor {
 public:
  ~Editor();
  Editor(const Editor&) = delete;
  Editor& operator=(const Editor&) = delete;

  // Os parâmetros agora (o plugin pode ligar, desligar ou esconder).
  std::vector<ParamInfo> params() const;
  // O usuário mudou um valor: o plugin recebe InstanceChanged. Volta com os
  // valores diferentes do padrão, depois do SyncPrivateData.
  std::vector<video::ParamSetting> set(const video::ParamSetting& value, double time);
  std::vector<video::ParamSetting> press(const std::string& button, double time);
  std::vector<video::ParamSetting> values();

  // O quadro canônico da instância (o da camada).
  int width() const;
  int height() const;

  // Overlay (etapa 9): o plugin desenha sobre o preview e usa o mouse.
  // false se o plugin não tem overlay ou ele falhou (overlayError()).
  bool hasOverlay();
  const std::string& overlayError() const { return overlayError_; }
  // w x h pixels cobrindo o quadro canônico; rgba de cima para baixo, sem
  // pré-multiplicação. time: quadro da camada.
  bool drawOverlay(double time, int w, int h, std::vector<std::uint8_t>* rgba, std::string* error);
  // x, y: coordenadas canônicas (origem embaixo à esquerda) numa área de
  // w x h pixels. true se o plugin usou o evento; os parâmetros que ele mudou
  // aparecem em values().
  bool pen(PenEvent kind, double time, int w, int h, double x, double y);
  void focus(bool gain, double time, int w, int h);
  // O desenho do overlay mudou (o plugin pediu ou mudou um parâmetro).
  bool overlayChanged();

  // Isolado: vazio enquanto o processo vive; senão, por que se perdeu.
  bool isolated() const { return remote_ != nullptr; }
  const std::string& lost() const;

 private:
  friend class Host;
  Editor() = default;

  std::shared_ptr<Binary> binary_;
  std::unique_ptr<Instance> instance_;
  std::unique_ptr<IsolatedEditor> remote_;
  std::unique_ptr<Overlay> overlay_;
  bool overlayTried_ = false;
  std::string overlayError_;
  video::EffectHost::Context context_ = video::EffectHost::Context::Filter;
};

class Host final : public video::EffectHost {
 public:
  Host();  // naar-ofxhost.exe ao lado do executável
  ~Host() override;
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  // Para as cadeias e os editores abertos depois.
  void setIsolation(IsolationOptions isolation);

  std::unique_ptr<video::EffectChain> create(const Setup& setup, std::string* error) override;
  // Editor do efeito no contexto, com o quadro e a taxa da camada.
  std::unique_ptr<Editor> edit(const video::EffectRef& effect, Context context, int width,
                               int height, Rational rate, std::int64_t frames, std::string* error);

 private:
  std::shared_ptr<Binary> binary(const std::string& path, std::string* error);

  IsolationOptions isolation() const;

  mutable Mutex mutex_;
  IsolationOptions isolation_;
  // Os binários usados ficam abertos até o host acabar (Unload no fim).
  std::map<std::string, std::shared_ptr<Binary>> binaries_;
};

}  // namespace naar::ofx
