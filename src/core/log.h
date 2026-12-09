#pragma once

// Log em arquivo rotativo com fila sem lock (seção 13).
//
// - Qualquer thread grava um registro de tamanho fixo numa fila MPSC sem
//   lock e sem alocação. Uma thread de fundo formata e escreve no arquivo.
// - Threads comuns usam info()/warn()/error()/debug() com std::format.
// - A thread de áudio usa só code(): grava um código numérico e dois inteiros,
//   sem formatação, sem relógio e sem acordar a thread de escrita. O registro
//   recebe a hora quando a thread de escrita o tira da fila (no máximo
//   Config::pollInterval depois).
// - Fila cheia: o registro é descartado e contado em droppedCount(); a thread
//   de escrita registra quantos foram perdidos.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>

namespace naar::log {

enum class Level : std::uint8_t { Debug, Info, Warn, Error };

struct Config {
  std::filesystem::path dir;
  std::string baseName = "naar";
  std::uint64_t maxFileBytes = 4ull * 1024 * 1024;
  int maxFiles = 5;  // naar.log + naar.1.log ... naar.(maxFiles-1).log
  std::chrono::milliseconds pollInterval{500};
};

// Abre (ou cria) o arquivo e inicia a thread de escrita. Devolve false se o
// arquivo não puder ser aberto; nesse caso os registros são descartados.
bool start(const Config& config);

// Esvazia a fila, fecha o arquivo e encerra a thread de escrita.
void stop();

// Nome curto da thread atual nos registros (até 15 caracteres).
void setThreadName(const char* name) noexcept;

std::uint64_t droppedCount() noexcept;

inline constexpr std::size_t kMaxTextBytes = 200;

namespace detail {
void pushText(Level level, const char* text, std::size_t length) noexcept;
}

template <typename... Args>
void write(Level level, std::format_string<Args...> fmt, Args&&... args) noexcept {
  char buffer[kMaxTextBytes];
  // format_to_n escreve num buffer fixo e não aloca para tipos básicos.
  const auto result = std::format_to_n(buffer, kMaxTextBytes, fmt, std::forward<Args>(args)...);
  const auto length = static_cast<std::size_t>(result.out - buffer);
  detail::pushText(level, buffer, length);
}

template <typename... Args>
void debug(std::format_string<Args...> fmt, Args&&... args) noexcept {
  write(Level::Debug, fmt, std::forward<Args>(args)...);
}
template <typename... Args>
void info(std::format_string<Args...> fmt, Args&&... args) noexcept {
  write(Level::Info, fmt, std::forward<Args>(args)...);
}
template <typename... Args>
void warn(std::format_string<Args...> fmt, Args&&... args) noexcept {
  write(Level::Warn, fmt, std::forward<Args>(args)...);
}
template <typename... Args>
void error(std::format_string<Args...> fmt, Args&&... args) noexcept {
  write(Level::Error, fmt, std::forward<Args>(args)...);
}

// Seguro na thread de áudio: sem alocação, sem lock, sem chamada ao sistema.
void code(std::uint32_t code, std::int64_t a = 0, std::int64_t b = 0) noexcept;

}  // namespace naar::log
