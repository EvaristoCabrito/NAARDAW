#pragma once

// Leitura e gravação atômica de arquivos pequenos (seção 4: grava em arquivo
// temporário e troca com ReplaceFileW).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace naar::platform {

std::optional<std::string> readFile(const std::filesystem::path& path);

// Grava em <path>.tmp e troca com o destino. Um leitor nunca vê o arquivo
// pela metade; uma queda no meio deixa o arquivo antigo intacto.
bool writeFileAtomic(const std::filesystem::path& path, std::string_view data);

// Tamanho e data de modificação (100 ns desde 1601), sem abrir o arquivo.
struct FileStamp {
  std::uint64_t size = 0;
  std::uint64_t writeTime = 0;
  bool exists = false;
};
FileStamp fileStamp(const std::filesystem::path& path);

}  // namespace naar::platform
