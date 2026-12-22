#include "plugins/module_arch.h"

#include <windows.h>

#include <fstream>

namespace naar::plugins {

namespace fs = std::filesystem;

ModuleArch peArch(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  IMAGE_DOS_HEADER dos{};
  if (!in.read(reinterpret_cast<char*>(&dos), sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
      dos.e_lfanew <= 0) {
    return ModuleArch::Unknown;
  }
  DWORD signature = 0;
  IMAGE_FILE_HEADER header{};
  in.seekg(dos.e_lfanew);
  if (!in.read(reinterpret_cast<char*>(&signature), sizeof(signature)) ||
      signature != IMAGE_NT_SIGNATURE ||
      !in.read(reinterpret_cast<char*>(&header), sizeof(header))) {
    return ModuleArch::Unknown;
  }
  switch (header.Machine) {
    case IMAGE_FILE_MACHINE_AMD64:
      return ModuleArch::X64;
    case IMAGE_FILE_MACHINE_I386:
      return ModuleArch::X86;
    case IMAGE_FILE_MACHINE_ARM64:
      return ModuleArch::Arm64;
    default:
      return ModuleArch::Unknown;
  }
}

fs::path moduleBinary(PluginFormat format, const fs::path& module) {
  std::error_code ec;
  if (format != PluginFormat::Vst3 || !fs::is_directory(module, ec)) {
    return module;
  }
  const fs::path contents = module / L"Contents";
  const fs::path x64 = contents / L"x86_64-win" / module.filename();
  const fs::path x86 = contents / L"x86-win" / module.filename();
  return !fs::exists(x64, ec) && fs::exists(x86, ec) ? x86 : x64;
}

bool isModule32(PluginFormat format, const fs::path& module) {
  return peArch(moduleBinary(format, module)) == ModuleArch::X86;
}

fs::path bridge32Dir(const fs::path& exeDir) {
  return exeDir / L"x86";
}

}  // namespace naar::plugins
