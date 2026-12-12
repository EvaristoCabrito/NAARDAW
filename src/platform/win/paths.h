#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace naar::platform {

// Pasta de dados do programa: %LOCALAPPDATA%\NAAR, ou a pasta dada por
// --data-dir (usada pelos testes e medições).
void setDataDirOverride(const std::filesystem::path& dir);
std::filesystem::path dataDir();

// C:\Windows\Fonts (pasta conhecida FOLDERID_Fonts).
std::filesystem::path fontsDir();

std::filesystem::path executablePath();

std::string toUtf8(const std::wstring& text);
std::wstring fromUtf8(std::string_view text);
inline std::filesystem::path fromUtf8Path(std::string_view text) {
  return std::filesystem::path(fromUtf8(text));
}

}  // namespace naar::platform
