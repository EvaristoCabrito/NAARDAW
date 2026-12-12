#pragma once

// Caixas de abrir e salvar do Windows (IFileOpenDialog / IFileSaveDialog).
// Thread da interface, com COM já iniciado.

#include <windows.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace naar::platform {

struct FileFilter {
  std::wstring name;     // "Projetos NAAR"
  std::wstring pattern;  // "*.naar"
};

std::vector<std::filesystem::path> openFileDialog(HWND owner, const std::wstring& title,
                                                  const std::vector<FileFilter>& filters,
                                                  bool multiple);
std::optional<std::filesystem::path> saveFileDialog(HWND owner, const std::wstring& title,
                                                    const std::vector<FileFilter>& filters,
                                                    const std::wstring& defaultExtension,
                                                    const std::filesystem::path& initial);

}  // namespace naar::platform
