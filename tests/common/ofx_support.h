#pragma once

// O naar-ofx-test nos testes (etapa 8): onde está, os ids dos plugins e a
// leitura dos blocos que ele desenha no topo do quadro (bits do quadro na
// primeira faixa, round(valor * 1000) na segunda).

#include <cstdint>
#include <filesystem>
#include <string>

#include "video/effects.h"

#ifndef NAAR_TEST_OFX_DIR
#error "NAAR_TEST_OFX_DIR: pasta <config> dos bundles OFX de teste"
#endif

namespace naar::test {

inline constexpr const char* kOfxFilter = "net.naar.ofxtest.filter";
inline constexpr const char* kOfxGenerator = "net.naar.ofxtest.generator";
inline constexpr const char* kOfxTransition = "net.naar.ofxtest.transition";
inline constexpr const char* kOfxBytes = "net.naar.ofxtest.bytes";
inline constexpr const char* kOfxMix = "net.naar.ofxtest.mix";
inline constexpr const char* kOfxCrash = "net.naar.ofxtest.crash";

inline std::filesystem::path ofxTestBinary() {
  return std::filesystem::path(NAAR_TEST_OFX_DIR) / "naar-ofx-test.ofx.bundle" / "Contents" /
         "Win64" / "naar-ofx-test.ofx";
}

inline video::EffectRef ofxEffect(const char* id) {
  video::EffectRef e;
  e.slot = 1;
  e.pluginId = id;
  e.versionMajor = 1;
  const std::u8string p = ofxTestBinary().u8string();
  e.path.assign(p.begin(), p.end());
  return e;
}

struct OfxMarks {
  int frame = -1;
  int value = -1;
};

// Lê os blocos num quadro de cima para baixo: brightness(x, y) devolve o
// brilho 0..1 no pixel (y = 0 é o topo). block: lado do bloco em pixels.
template <typename Brightness>
OfxMarks readOfxMarksTopDown(Brightness brightness, int block) {
  OfxMarks m;
  m.frame = 0;
  m.value = 0;
  for (int row = 0; row < 2; ++row) {
    const int y = row * block + block / 2;
    int bits = 0;
    for (int bit = 0; bit < 16; ++bit) {
      if (brightness(bit * block + block / 2, y) > 0.5) {
        bits |= 1 << bit;
      }
    }
    (row == 0 ? m.frame : m.value) = bits;
  }
  return m;
}

// Imagem do host OFX: linhas de baixo para cima.
inline OfxMarks readOfxMarks(const video::CpuImage& img, int block) {
  return readOfxMarksTopDown(
      [&](int x, int y) {
        const float* p = img.row(img.height - 1 - y) + static_cast<std::size_t>(x) * 4;
        return (p[0] + p[1] + p[2]) / 3.0;
      },
      block);
}

}  // namespace naar::test
