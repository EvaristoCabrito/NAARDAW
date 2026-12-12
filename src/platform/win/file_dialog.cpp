#include "platform/win/file_dialog.h"

#include <shobjidl.h>
#include <wrl/client.h>

namespace naar::platform {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

void setFilters(IFileDialog* dialog, const std::vector<FileFilter>& filters) {
  std::vector<COMDLG_FILTERSPEC> specs;
  specs.reserve(filters.size());
  for (const FileFilter& f : filters) {
    specs.push_back({f.name.c_str(), f.pattern.c_str()});
  }
  if (!specs.empty()) {
    dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
    dialog->SetFileTypeIndex(1);
  }
}

std::optional<fs::path> itemPath(IShellItem* item) {
  PWSTR raw = nullptr;
  if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || raw == nullptr) {
    return std::nullopt;
  }
  fs::path p(raw);
  CoTaskMemFree(raw);
  return p;
}

}  // namespace

std::vector<fs::path> openFileDialog(HWND owner, const std::wstring& title,
                                     const std::vector<FileFilter>& filters, bool multiple) {
  std::vector<fs::path> out;
  ComPtr<IFileOpenDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog)))) {
    return out;
  }
  FILEOPENDIALOGOPTIONS options = 0;
  dialog->GetOptions(&options);
  options |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
  if (multiple) {
    options |= FOS_ALLOWMULTISELECT;
  }
  dialog->SetOptions(options);
  dialog->SetTitle(title.c_str());
  setFilters(dialog.Get(), filters);
  if (FAILED(dialog->Show(owner))) {
    return out;  // cancelado
  }
  ComPtr<IShellItemArray> items;
  if (FAILED(dialog->GetResults(&items))) {
    return out;
  }
  DWORD count = 0;
  items->GetCount(&count);
  for (DWORD i = 0; i < count; ++i) {
    ComPtr<IShellItem> item;
    if (SUCCEEDED(items->GetItemAt(i, &item))) {
      if (auto p = itemPath(item.Get())) {
        out.push_back(std::move(*p));
      }
    }
  }
  return out;
}

std::optional<fs::path> saveFileDialog(HWND owner, const std::wstring& title,
                                       const std::vector<FileFilter>& filters,
                                       const std::wstring& defaultExtension,
                                       const fs::path& initial) {
  ComPtr<IFileSaveDialog> dialog;
  if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog)))) {
    return std::nullopt;
  }
  FILEOPENDIALOGOPTIONS options = 0;
  dialog->GetOptions(&options);
  dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST);
  dialog->SetTitle(title.c_str());
  setFilters(dialog.Get(), filters);
  dialog->SetDefaultExtension(defaultExtension.c_str());
  if (!initial.empty()) {
    dialog->SetFileName(initial.filename().c_str());
    ComPtr<IShellItem> folder;
    if (initial.has_parent_path() &&
        SUCCEEDED(SHCreateItemFromParsingName(initial.parent_path().c_str(), nullptr,
                                              IID_PPV_ARGS(&folder)))) {
      dialog->SetFolder(folder.Get());
    }
  }
  if (FAILED(dialog->Show(owner))) {
    return std::nullopt;
  }
  ComPtr<IShellItem> item;
  if (FAILED(dialog->GetResult(&item))) {
    return std::nullopt;
  }
  return itemPath(item.Get());
}

}  // namespace naar::platform
