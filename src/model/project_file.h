#pragma once

// Arquivo de projeto .naar (seção 4): JSON UTF-8 com "format": 1.
//
// Este módulo só converte entre Project e texto. Gravar no disco (atômico,
// com os estados grandes em Projeto_dados/states/) é de ui/project_io.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "model/project.h"

namespace naar::model {

// Estados de plugin acima disso vão para arquivo próprio.
inline constexpr std::size_t kInlineStateLimit = 64 * 1024;

// Um estado grande: o JSON guarda o caminho relativo; o conteúdo vai para
// <projeto>_dados/<relativePath>.
struct ExternalState {
  std::string relativePath;  // ex.: "states/42.bin"
  Blob bytes;
};

struct SerializedProject {
  std::string json;
  std::vector<ExternalState> states;
};

// projectDir: pasta do .naar, para gravar os caminhos de mídia relativos.
// Vazia: caminhos absolutos.
SerializedProject serializeProject(const Project& project, const std::filesystem::path& projectDir);

// Lê os estados grandes do disco. Devolve false se o arquivo não existir.
using StateReader = bool (*)(void* context, const std::string& relativePath,
                             std::vector<std::uint8_t>* out);

struct ParseOptions {
  std::filesystem::path projectDir;  // para resolver caminhos relativos
  StateReader readState = nullptr;
  void* readStateContext = nullptr;
};

// Recusa (devolve false e explica em *error) qualquer arquivo inválido:
// JSON quebrado, campo do tipo errado, referência para id inexistente, id
// repetido, formato mais novo que o programa.
bool parseProject(std::string_view json, const ParseOptions& options, Project* out,
                  std::string* error);

// Nome da pasta de dados: "Música.naar" -> "Música_dados".
std::filesystem::path projectDataDir(const std::filesystem::path& projectFile);

// Base64 (RFC 4648, com '=').
std::string base64Encode(std::span<const std::uint8_t> bytes);
bool base64Decode(std::string_view text, std::vector<std::uint8_t>* out);

}  // namespace naar::model
