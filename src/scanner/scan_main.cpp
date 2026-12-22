// naar-scan.exe: lê um módulo de plugin num processo separado (seção 6).
//
//   naar-scan.exe --vst3 <módulo> --out <arquivo.json>
//   naar-scan.exe --clap <módulo> --out <arquivo.json>
//   naar-scan.exe --lv2 <pacote .lv2> --out <arquivo.json>
//   naar-scan.exe --ofx <binário .ofx> --out <arquivo.json>
//
// Saída: 0 = ok; 2 = o módulo não pôde ser lido; 3 = o plugin caiu (exceção
// capturada). Qualquer outro código é uma queda do processo. O processo que
// chamou mata este se passar do limite de tempo.

#include <windows.h>
#include <ole2.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "ofx/host.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"
#include "plugins/clap/clap_instance.h"
#if NAAR_WITH_LV2
#include "plugins/lv2/lv2_instance.h"
#endif
#include "plugins/vst3/vst3_instance.h"
#include "scanner/plugin_cache.h"

namespace {

constexpr int kExitOk = 0;
constexpr int kExitFailed = 2;
constexpr int kExitCrashed = 3;
constexpr int kExitUsage = 64;

}  // namespace

int wmain(int argc, wchar_t** argv) {
  // Sem caixas de diálogo de erro: uma queda só encerra o processo.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);

  std::wstring module;
  std::wstring out;
  bool clap = false;
  bool ofx = false;
  bool lv2 = false;
  for (int i = 1; i + 1 < argc; ++i) {
    const std::wstring arg = argv[i];
    if (arg == L"--vst3" || arg == L"--clap" || arg == L"--ofx" || arg == L"--lv2") {
      clap = arg == L"--clap";
      ofx = arg == L"--ofx";
      lv2 = arg == L"--lv2";
      module = argv[++i];
    } else if (arg == L"--out") {
      out = argv[++i];
    }
  }
  if (module.empty() || out.empty()) {
    std::fputs("uso: naar-scan.exe --vst3|--clap|--lv2|--ofx <modulo> --out <arquivo.json>\n",
               stderr);
    return kExitUsage;
  }

  if (ofx) {
    // Load, Describe e DescribeInContext aqui: um plugin que cai derruba só
    // este processo, e o módulo vai para a lista de bloqueio.
    std::vector<naar::ofx::PluginInfo> effects;
    std::string error;
    const bool ok = naar::ofx::describeBinary(module, &effects, &error);
    naar::platform::writeFileAtomic(out, naar::scanner::serializeEffects(effects, error));
    return ok ? kExitOk : kExitFailed;
  }

  // Plugins esperam OLE iniciado na thread principal, como no host.
  OleInitialize(nullptr);

  std::vector<naar::plugins::PluginDescription> list;
  std::string error;
  std::uint32_t crash = 0;
  const std::string path = naar::platform::toUtf8(module);
  bool ok = false;
  if (lv2) {
#if NAAR_WITH_LV2
    ok = naar::plugins::lv2::describeBundle(path, true, list, &error, &crash);
#else
    error = "LV2 não existe na ponte de 32 bits";
#endif
  } else if (clap) {
    ok = naar::plugins::clap::describeModule(path, true, list, &error, &crash);
  } else {
    ok = naar::plugins::vst3::describeModule(path, true, list, &error, &crash);
  }
  naar::platform::writeFileAtomic(out, naar::scanner::serializeDescriptions(list, error));
  const int code = ok ? kExitOk : (crash != 0 ? kExitCrashed : kExitFailed);
  if (crash != 0) {
    // O plugin está num estado inválido: sai sem destrutores nem DllMain.
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
  }
  OleUninitialize();
  return code;
}
