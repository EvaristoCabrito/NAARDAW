#pragma once

// Protocolo entre o NAAR e o naar-ofxhost.exe (efeitos OFX isolados, etapa
// 9). Controle pelo pipe (sandbox/pipe_io.h, sandbox/wire.h); as imagens de
// uma renderização numa memória compartilhada que o NAAR cria e o processo
// abre pelo nome.
//
// Um processo por efeito isolado: ou um efeito de cadeia (Chain, Render,
// Purge) ou um editor (Edit e os pedidos do editor e do overlay).

#include <cstdint>
#include <string>
#include <vector>

#include "ofx/host.h"
#include "sandbox/wire.h"
#include "video/effects.h"

namespace naar::ofx::isolation {

inline constexpr std::uint32_t kProtocolVersion = 1;

enum class Op : std::uint32_t {
  Hello = 1,
  Chain,  // Setup com um efeito -> a cadeia dele
  Render,
  Purge,
  Edit,  // efeito, contexto, quadro, taxa, quadros -> o editor
  Set,   // Set, Press e Values respondem os valores e os parâmetros
  Press,
  Values,
  Overlay,  // tem overlay? (e o erro, se não)
  DrawOverlay,
  Pen,
  Focus,
  OverlayChanged,
  Quit,
};

// Resposta: Ok com o corpo do pedido; Failed com a mensagem de erro.
enum class Status : std::uint32_t { Ok = 0, Failed = 1 };

// Onde uma imagem está na memória compartilhada (floats RGBA, de baixo para
// cima, como video::CpuImage). width 0: sem imagem.
struct ImageSlot {
  int width = 0;
  int height = 0;
  std::uint64_t offset = 0;  // bytes desde o começo da memória

  std::uint64_t bytes() const {
    return static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) * 4 *
           sizeof(float);
  }
};

void write(sandbox::Writer& w, const video::EffectRef& e);
video::EffectRef readEffect(sandbox::Reader& r);
// O Setup sem os efeitos (vão à parte).
void write(sandbox::Writer& w, const video::EffectHost::Setup& s);
video::EffectHost::Setup readSetup(sandbox::Reader& r);
void write(sandbox::Writer& w, const std::vector<video::ParamSetting>& values);
std::vector<video::ParamSetting> readSettings(sandbox::Reader& r);
void write(sandbox::Writer& w, const std::vector<ParamInfo>& params);
std::vector<ParamInfo> readParams(sandbox::Reader& r);
void write(sandbox::Writer& w, const ImageSlot& s);
ImageSlot readImageSlot(sandbox::Reader& r);

}  // namespace naar::ofx::isolation
