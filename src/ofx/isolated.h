#pragma once

// Efeitos OFX isolados (etapa 9, seção 6): o efeito com EffectRef::isolated
// roda num naar-ofxhost.exe só dele, e o editor do inspetor num outro. Se o
// plugin cair ou travar, o processo acaba e só aquele efeito falha: a cadeia
// devolve o erro e o NAAR continua. O processo morto não volta sozinho; a
// cadeia nova (outro clip, efeitos mudados) abre outro.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "core/time.h"
#include "ofx/host.h"
#include "video/effects.h"

namespace naar::sandbox {
class Writer;
}

namespace naar::ofx {

namespace isolation {
enum class Op : std::uint32_t;
}

// naar-ofxhost.exe ao lado do executável.
std::filesystem::path defaultOfxHostExe();

class IsolatedProcess;

// Um efeito da cadeia de uma camada no processo isolado.
class IsolatedStage {
 public:
  // setup.effects: o efeito, só ele. nullptr e *error se o processo não
  // abriu ou o plugin recusou.
  static std::unique_ptr<IsolatedStage> create(const IsolationOptions& options,
                                               const video::EffectHost::Setup& setup,
                                               std::string* error);
  ~IsolatedStage();
  IsolatedStage(const IsolatedStage&) = delete;
  IsolatedStage& operator=(const IsolatedStage&) = delete;

  // Como EffectChain::render; frame.inputs só com as entradas deste efeito.
  bool render(const video::EffectChain::Frame& frame, const video::CpuImage* from,
              const video::CpuImage* to, video::CpuImage* out, std::string* error);
  void purge();

 private:
  IsolatedStage() = default;
  bool reserve(std::uint64_t bytes, std::string* error);

  std::unique_ptr<IsolatedProcess> process_;
  std::uint32_t timeoutMs_ = 0;
  void* mapping_ = nullptr;  // HANDLE
  std::uint8_t* view_ = nullptr;
  std::uint64_t capacity_ = 0;
  std::string mappingName_;
  std::uint32_t generation_ = 0;
};

// O editor de um efeito isolado: os mesmos pedidos de ofx::Editor.
class IsolatedEditor {
 public:
  static std::unique_ptr<IsolatedEditor> create(const IsolationOptions& options,
                                                const video::EffectRef& effect,
                                                video::EffectHost::Context context, int width,
                                                int height, Rational rate, std::int64_t frames,
                                                std::string* error);
  ~IsolatedEditor();
  IsolatedEditor(const IsolatedEditor&) = delete;
  IsolatedEditor& operator=(const IsolatedEditor&) = delete;

  // Processo perdido: as respostas são as últimas que vieram.
  std::vector<ParamInfo> params() const { return params_; }
  std::vector<video::ParamSetting> set(const video::ParamSetting& value, double time);
  std::vector<video::ParamSetting> press(const std::string& button, double time);
  std::vector<video::ParamSetting> values();
  int width() const { return width_; }
  int height() const { return height_; }

  bool hasOverlay(std::string* error);
  bool drawOverlay(double time, int w, int h, std::vector<std::uint8_t>* rgba, std::string* error);
  bool pen(PenEvent kind, double time, int w, int h, double x, double y);
  void focus(bool gain, double time, int w, int h);
  bool overlayChanged();

  // Vazio enquanto o processo vive; senão, o motivo (caiu, travou).
  const std::string& lost() const;

 private:
  IsolatedEditor() = default;
  std::vector<video::ParamSetting> settingsCall(isolation::Op op, const sandbox::Writer& request);

  std::unique_ptr<IsolatedProcess> process_;
  std::vector<ParamInfo> params_;
  std::vector<video::ParamSetting> values_;
  int width_ = 1;
  int height_ = 1;
  bool overlayAsked_ = false;
  bool overlay_ = false;
  std::string overlayError_;
};

}  // namespace naar::ofx
