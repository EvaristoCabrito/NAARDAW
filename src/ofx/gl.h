#pragma once

// OpenGL fora da tela para a renderização OFX por GPU (etapa 9, seção 8).
// Cada instância OFX que renderiza por OpenGL tem o próprio contexto, num
// pbuffer: a instância renderiza em qualquer thread, uma vez por vez, e o
// contexto vai junto. A saída é uma textura float RGBA presa a um
// framebuffer; o host lê o resultado de volta para a imagem da camada.
//
// Exige OpenGL 3.0 (framebuffers e texturas float de qualquer tamanho), com
// o perfil de compatibilidade que o wglCreateContext dá: os plugins usam o
// pipeline fixo (glBegin, glOrtho) e GLSL 1.20.

#include <memory>
#include <string>

#include "video/effects.h"

namespace naar::ofx::gl {

struct Info {
  bool available = false;
  std::string vendor;
  std::string renderer;
  std::string version;
  std::string reason;  // por que não há OpenGL
};
// Abre o OpenGL na primeira chamada (uma janela oculta numa thread própria).
const Info& info();

class Context {
 public:
  // nullptr e *error se não há OpenGL 3.0.
  static std::unique_ptr<Context> create(std::string* error);
  ~Context();
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;

  // Torna o contexto corrente nesta thread até o fim do escopo; depois volta
  // o que era corrente antes.
  class Scope {
   public:
    explicit Scope(Context& context);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    bool ok() const { return ok_; }

   private:
    void* previousDc_ = nullptr;
    void* previousRc_ = nullptr;
    bool ok_ = false;
  };

  // Textura GL_TEXTURE_2D float RGBA com a imagem (linhas de baixo para
  // cima, como no OpenGL). 0 se faltou memória.
  unsigned upload(const video::CpuImage& image);
  static void destroy(unsigned texture);

  // Saída w x h: textura presa ao framebuffer, que fica sendo o alvo do
  // desenho, com a viewport e a projeção em pixels (origem embaixo à
  // esquerda). Devolve a textura; 0 se o framebuffer não ficou completo.
  unsigned beginOutput(int w, int h);
  // Troca a projeção da saída: w x h unidades cobrem a saída inteira
  // (overlays: o quadro canônico do efeito).
  static void project(double w, double h);
  // Lê a saída para out, a partir da coluna x e da linha y.
  void readOutput(video::CpuImage* out, int x, int y);
  // Larga a saída e o estado que o plugin deixou.
  void endOutput();

 private:
  Context() = default;

  void* pbuffer_ = nullptr;
  void* dc_ = nullptr;
  void* rc_ = nullptr;
  unsigned framebuffer_ = 0;
  unsigned output_ = 0;
  int outputWidth_ = 0;
  int outputHeight_ = 0;
};

}  // namespace naar::ofx::gl
