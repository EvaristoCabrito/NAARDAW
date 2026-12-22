#pragma once

// Host OFX do NAAR (seção 8). O vídeo pede cadeias de efeitos pelo
// video::EffectHost; o inspetor abre um Editor para mudar parâmetros como o
// usuário (o plugin recebe InstanceChanged e pode mudar outros); o naar-scan
// descreve os binários com describeBinary e guarda o resultado no cache.
//
// Um plugin OFX que trava derruba o app nesta versão (seção 8).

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

// Instância para editar parâmetros fora da renderização.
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

 private:
  friend class Host;
  Editor() = default;

  std::shared_ptr<Binary> binary_;
  std::unique_ptr<Instance> instance_;
  video::EffectHost::Context context_ = video::EffectHost::Context::Filter;
};

class Host final : public video::EffectHost {
 public:
  Host();
  ~Host() override;
  Host(const Host&) = delete;
  Host& operator=(const Host&) = delete;

  std::unique_ptr<video::EffectChain> create(const Setup& setup, std::string* error) override;
  // Editor do efeito no contexto, com o quadro e a taxa da camada.
  std::unique_ptr<Editor> edit(const video::EffectRef& effect, Context context, int width,
                               int height, Rational rate, std::int64_t frames, std::string* error);

 private:
  std::shared_ptr<Binary> binary(const std::string& path, std::string* error);

  Mutex mutex_;
  // Os binários usados ficam abertos até o host acabar (Unload no fim).
  std::map<std::string, std::shared_ptr<Binary>> binaries_;
};

}  // namespace naar::ofx
