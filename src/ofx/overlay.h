#pragma once

// Overlays OFX (etapa 9, seção 8): o interact que o plugin desenha por
// OpenGL sobre o preview e que recebe o mouse (OfxInteractSuiteV1). O host
// desenha num framebuffer fora da tela, do tamanho da área do preview, com a
// projeção no quadro canônico da instância; a interface põe a imagem sobre o
// clip. Um parâmetro que o plugin muda num evento do mouse vai ao plugin como
// InstanceChanged (kOfxChangePluginEdited), como na edição pelo inspetor.

#include <ofxImageEffect.h>
#include <ofxInteract.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ofx/gl.h"
#include "ofx/host.h"
#include "ofx/properties.h"

namespace naar::ofx {

class Instance;
class Overlay;

// Handle de interact (descritor ou instância): o conjunto de propriedades e
// o overlay dono.
struct Interact {
  OfxInteractHandle handle() { return reinterpret_cast<OfxInteractHandle>(this); }
  static Interact* from(OfxInteractHandle h);

  std::uint32_t magic = kMagic;
  PropertySet props;
  Overlay* owner = nullptr;
  static constexpr std::uint32_t kMagic = 0x4E494E54u;  // "NINT"
};

class Overlay {
 public:
  // O overlay da instância. nullptr sem *error se o plugin não tem overlay;
  // nullptr com *error se tem e recusou.
  static std::unique_ptr<Overlay> create(Instance* instance, std::string* error);
  ~Overlay();
  Overlay(const Overlay&) = delete;
  Overlay& operator=(const Overlay&) = delete;

  // Área do preview: width x height pixels cobrem o quadro canônico inteiro.
  struct View {
    int width = 1;
    int height = 1;
    double time = 0.0;  // quadro da camada
  };
  // rgba: linhas de cima para baixo, RGBA de 8 bits sem pré-multiplicação.
  // false e *error sem OpenGL ou se o plugin falhou.
  bool draw(const View& view, std::vector<std::uint8_t>* rgba, std::string* error);
  // x, y: coordenadas canônicas (origem embaixo à esquerda). true se o plugin
  // usou o evento.
  bool pen(PenEvent kind, const View& view, double x, double y, double pressure);
  void focus(bool gain, const View& view);
  // O plugin pediu para redesenhar ou mudou um parâmetro desde a última vez.
  bool takeRedraw();
  void requestRedraw() { redraw_ = true; }

 private:
  Overlay(Instance* instance, OfxPluginEntryPoint* entry);
  OfxStatus call(const char* action, Interact& interact, PropertySet* in);
  PropertySet args(const View& view);

  Instance* instance_;
  OfxPluginEntryPoint* entry_;
  Interact descriptor_;
  Interact interact_;
  bool created_ = false;
  bool redraw_ = true;
  std::unique_ptr<gl::Context> gl_;
};

const OfxInteractSuiteV1* interactSuite();

}  // namespace naar::ofx
