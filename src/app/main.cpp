// naar.exe

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>

#include "core/log.h"
#include "platform/win/crash.h"
#include "platform/win/main_window.h"
#include "platform/win/paths.h"
#include "platform/win/process_stats.h"
#include "platform/win/rt_check_win.h"

namespace {

struct Options {
  naar::platform::MainWindowOptions window;
  std::wstring dataDir;
  bool testCrash = false;
  std::wstring unknown;
};

Options parseArguments() {
  Options o;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argv == nullptr) {
    return o;
  }
  for (int i = 1; i < argc; ++i) {
    const std::wstring arg = argv[i];
    const bool hasValue = i + 1 < argc;
    if (arg == L"--measure-startup") {
      o.window.measureStartup = true;
    } else if (arg == L"--measure-idle" && hasValue) {
      o.window.measureIdleSeconds = std::max(1, _wtoi(argv[++i]));
    } else if (arg == L"--out" && hasValue) {
      o.window.measureOut = argv[++i];
      o.window.audio.out = o.window.measureOut;
    } else if (arg == L"--measure-audio" && hasValue) {
      o.window.audio.seconds = std::max(1, _wtoi(argv[++i]));
    } else if (arg == L"--audio-mode" && hasValue) {
      const std::wstring mode = argv[++i];
      o.window.audio.overrideMode = true;
      o.window.audio.mode = mode == L"exclusive" ? naar::platform::ShareMode::Exclusive
                                                 : naar::platform::ShareMode::Shared;
    } else if (arg == L"--audio-block" && hasValue) {
      o.window.audio.blockSize = static_cast<std::uint32_t>(std::max(16, _wtoi(argv[++i])));
    } else if (arg == L"--audio-rate" && hasValue) {
      o.window.audio.sampleRate = static_cast<std::uint32_t>(std::max(0, _wtoi(argv[++i])));
    } else if (arg == L"--audio-plugin" && hasValue) {
      o.window.audio.pluginPath = argv[++i];
    } else if (arg == L"--audio-audible") {
      o.window.audio.audible = true;
    } else if (arg == L"--data-dir" && hasValue) {
      o.dataDir = argv[++i];
    } else if (arg == L"--test-crash") {
      o.testCrash = true;
    } else {
      o.unknown += arg + L" ";
    }
  }
  LocalFree(reinterpret_cast<HLOCAL>(argv));
  return o;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  const Options options = parseArguments();
  if (!options.dataDir.empty()) {
    naar::platform::setDataDirOverride(options.dataDir);
  }
  const auto dataDir = naar::platform::dataDir();
  naar::platform::installCrashHandler(dataDir / L"crashes");
  naar::platform::installRealtimeChecks();

  naar::log::setThreadName("ui");
  naar::log::Config logConfig;
  logConfig.dir = dataDir / L"logs";
  naar::log::start(logConfig);
  naar::log::info("NAAR {} iniciando ({:.1f} ms desde a criação do processo)", NAAR_VERSION,
                  naar::platform::msSinceProcessStart());
  if (!options.unknown.empty()) {
    naar::log::warn("Argumentos ignorados: {}", naar::platform::toUtf8(options.unknown));
  }

  if (options.testCrash) {
    naar::log::info("--test-crash: provocando falha");
    naar::log::stop();
    naar::platform::triggerTestCrash();
  }

  // OLE (editores de plugin) é iniciado só ao carregar o primeiro plugin.
  const int exitCode = naar::platform::runMainWindow(instance, options.window);
  naar::log::info("NAAR encerrando (código {})", exitCode);
  naar::log::stop();
  return exitCode;
}
