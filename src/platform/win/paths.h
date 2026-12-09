#pragma once

#include <filesystem>
#include <string>

namespace naar::platform {

// Pasta de dados do programa: %LOCALAPPDATA%\NAAR, ou a pasta dada por
// --data-dir (usada pelos testes e medições).
void setDataDirOverride(const std::filesystem::path& dir);
std::filesystem::path dataDir();

// C:\Windows\Fonts (pasta conhecida FOLDERID_Fonts).
std::filesystem::path fontsDir();

std::filesystem::path executablePath();

std::string toUtf8(const std::wstring& text);

}  // namespace naar::platform
