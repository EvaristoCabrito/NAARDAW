#pragma once

// Codificadores de vídeo da exportação (seção 11): qual H.264 e qual HEVC a
// máquina tem. Por hardware, nesta ordem: NVENC (NVIDIA), AMF (AMD) e QSV
// (Intel). Sem nenhum, o do Media Foundation do Windows.
//
// Cada candidato é testado abrindo o codificador e codificando um quadro: o
// FFmpeg compila todos, e só o driver diz se a placa existe.

#include <string>

namespace naar::render {

struct EncoderChoice {
  std::string name;  // nome no FFmpeg; vazio: nenhum funcionou
  bool hardware = false;
};

struct EncoderSupport {
  EncoderChoice h264;
  EncoderChoice hevc;
};

// A primeira chamada testa (até um segundo); as seguintes devolvem o mesmo
// resultado. Pode ser chamada de qualquer thread.
const EncoderSupport& detectEncoders();

}  // namespace naar::render
