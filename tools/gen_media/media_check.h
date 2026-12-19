#pragma once

// Conferência de arquivos exportados (etapa 7, seção 15).
//
// analyze: decodifica o arquivo com o FFmpeg e grava, para o
// tools/check_sync.py, o brilho médio de cada quadro (CSV com o instante de
// cada um), o áudio em mono float 32 e um JSON com a taxa e o instante da
// primeira amostra.
//
// openWithMediaFoundation: abre e decodifica o arquivo inteiro pelo Media
// Foundation, o mesmo caminho do player do Windows, e conta quadros e
// amostras. Com outPrefix, grava a mesma análise do analyze (para o
// check_sync.py medir a sincronia como o Windows toca o arquivo).

#include <cstdint>
#include <filesystem>
#include <string>

namespace naar::testmedia {

bool analyze(const std::filesystem::path& file, const std::filesystem::path& outPrefix,
             std::string* error);

struct PlaybackCheck {
  std::int64_t videoFrames = 0;
  std::int64_t audioSamples = 0;  // por canal
  int sampleRate = 0;
  int width = 0;
  int height = 0;
  double durationSeconds = 0.0;
  bool unavailable = false;  // a máquina não tem o Media Foundation
};
bool openWithMediaFoundation(const std::filesystem::path& file,
                             const std::filesystem::path& outPrefix, PlaybackCheck* out,
                             std::string* error);

}  // namespace naar::testmedia
