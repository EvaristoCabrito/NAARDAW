// Nome, empresa e versão: os créditos do Sobre e as informações de versão
// dos três executáveis saem da mesma origem (naar_version.h).

#include <doctest/doctest.h>

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

#include "naar_version.h"
#include "platform/win/paths.h"
#include "plugins/module_arch.h"

namespace {

// Um texto de StringFileInfo do executável, no bloco pt-BR Unicode.
std::string versionString(const char* exeUtf8, const wchar_t* key) {
  const std::wstring exe = naar::platform::fromUtf8(exeUtf8);
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &handle);
  if (size == 0) {
    return {};
  }
  std::vector<unsigned char> data(size);
  if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) {
    return {};
  }
  const std::wstring path = std::wstring(L"\\StringFileInfo\\041604B0\\") + key;
  void* value = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(data.data(), path.c_str(), &value, &length) || length == 0) {
    return {};
  }
  return naar::platform::toUtf8(static_cast<const wchar_t*>(value));
}

}  // namespace

TEST_CASE("versão: os créditos dizem NAAR DAW by Unlimited Data Games") {
  CHECK(std::string(NAAR_PRODUCT_NAME " by " NAAR_COMPANY_NAME) ==
        "NAAR DAW by Unlimited Data Games");
  CHECK(std::string(NAAR_VERSION) == std::to_string(NAAR_VERSION_MAJOR) + "." +
                                         std::to_string(NAAR_VERSION_MINOR) + "." +
                                         std::to_string(NAAR_VERSION_PATCH));
}

TEST_CASE(
    "versão: naar.exe, naar-scan.exe, naar-plughost.exe e naar-ofxhost.exe trazem nome, "
    "empresa e versão") {
  const char* exes[] = {NAAR_EXE_PATH, NAAR_SCAN_EXE_PATH, NAAR_PLUGHOST_EXE_PATH,
                        NAAR_OFXHOST_EXE_PATH};
  const char* names[] = {"naar.exe", "naar-scan.exe", "naar-plughost.exe", "naar-ofxhost.exe"};
  for (int i = 0; i < 4; ++i) {
    CAPTURE(names[i]);
    CHECK(versionString(exes[i], L"ProductName") == NAAR_PRODUCT_NAME);
    CHECK(versionString(exes[i], L"CompanyName") == NAAR_COMPANY_NAME);
    CHECK(versionString(exes[i], L"ProductVersion") == NAAR_VERSION);
    CHECK(versionString(exes[i], L"OriginalFilename") == names[i]);
  }
}

#if NAAR_HAS_BRIDGE32
TEST_CASE("versão (etapa 9): naar-scan32.exe e naar-plughost32.exe, na pasta x86 do naar.exe") {
  const std::filesystem::path dir =
      naar::plugins::bridge32Dir(std::filesystem::path(NAAR_PLUGHOST_EXE_PATH).parent_path());
  for (const char* name : {"naar-scan32.exe", "naar-plughost32.exe"}) {
    CAPTURE(name);
    const std::string exe = naar::platform::toUtf8((dir / name).wstring());
    CHECK(versionString(exe.c_str(), L"ProductName") == NAAR_PRODUCT_NAME);
    CHECK(versionString(exe.c_str(), L"CompanyName") == NAAR_COMPANY_NAME);
    CHECK(versionString(exe.c_str(), L"ProductVersion") == NAAR_VERSION);
    CHECK(versionString(exe.c_str(), L"OriginalFilename") == name);
  }
}
#endif
