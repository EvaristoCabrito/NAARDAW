// naar.exe

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <string>

#include "core/log.h"
#include "naar_version.h"
#include "platform/win/crash.h"
#include "platform/win/main_window.h"
#include "platform/win/paths.h"
#include "platform/win/process_stats.h"
#include "platform/win/rt_check_win.h"
#include "ui/bench.h"
#include "ui/export_cli.h"
#include "ui/soak.h"

namespace {

struct Options {
  naar::platform::MainWindowOptions window;
  std::wstring dataDir;
  bool testCrash = false;
  bool bench = false;
  naar::ui::BenchOptions benchOptions;
  bool exportMode = false;
  naar::ui::ExportCliOptions exportOptions;
  naar::ui::SoakOptions soakOptions;  // --soak-project (etapa 10)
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
      o.window.studio.measure.out = o.window.measureOut;
      o.benchOptions.out = o.window.measureOut;
      o.exportOptions.out = o.window.measureOut;
      o.soakOptions.out = o.window.measureOut;
    } else if (arg == L"--measure-audio" && hasValue) {
      o.window.studio.measure.seconds = std::max(1, _wtoi(argv[++i]));
    } else if (arg == L"--audio-mode" && hasValue) {
      const std::wstring mode = argv[++i];
      o.window.studio.measure.overrideMode = true;
      o.window.studio.measure.mode = mode == L"exclusive" ? naar::platform::ShareMode::Exclusive
                                                          : naar::platform::ShareMode::Shared;
    } else if (arg == L"--audio-api" && hasValue) {
      const std::wstring api = argv[++i];
      o.window.studio.measure.overrideApi = true;
      o.window.studio.measure.api = api == L"ks" ? naar::platform::AudioApi::KernelStreaming
                                                 : naar::platform::AudioApi::Wasapi;
    } else if (arg == L"--audio-block" && hasValue) {
      o.window.studio.measure.blockSize =
          static_cast<std::uint32_t>(std::max(16, _wtoi(argv[++i])));
    } else if (arg == L"--audio-rate" && hasValue) {
      o.window.studio.measure.sampleRate =
          static_cast<std::uint32_t>(std::max(0, _wtoi(argv[++i])));
    } else if (arg == L"--audio-plugin" && hasValue) {
      o.window.studio.measure.pluginPath = argv[++i];
    } else if (arg == L"--audio-audible") {
      o.window.studio.measure.audible = true;
    } else if (arg == L"--bench" && hasValue) {
      o.bench = true;
      o.benchOptions.project = argv[++i];
    } else if (arg == L"--soak-project" && hasValue) {
      o.soakOptions.projects.emplace_back(argv[++i]);
    } else if (arg == L"--soak-hours" && hasValue) {
      o.soakOptions.hours = std::max(0.001, _wtof(argv[++i]));
    } else if (arg == L"--soak-minutes" && hasValue) {
      o.soakOptions.minutesEach = std::max(0.1, _wtof(argv[++i]));
    } else if (arg == L"--soak-sample-seconds" && hasValue) {
      o.soakOptions.sampleSeconds = std::max(1.0, _wtof(argv[++i]));
    } else if (arg == L"--export" && hasValue) {
      o.exportMode = true;
      o.exportOptions.project = argv[++i];
    } else if (arg == L"--preset" && hasValue) {
      o.exportOptions.preset = naar::platform::toUtf8(argv[++i]);
    } else if (arg == L"--report" && hasValue) {
      o.exportOptions.report = argv[++i];
    } else if (arg == L"--start" && hasValue) {
      o.exportOptions.startSeconds = std::max(0.0, _wtof(argv[++i]));
    } else if (arg == L"--end" && hasValue) {
      o.exportOptions.endSeconds = _wtof(argv[++i]);
    } else if (arg == L"--tail" && hasValue) {
      o.exportOptions.tailSeconds = std::max(0.0, _wtof(argv[++i]));
    } else if (arg == L"--width" && hasValue) {
      o.exportOptions.width = std::max(0, _wtoi(argv[++i]));
    } else if (arg == L"--height" && hasValue) {
      o.exportOptions.height = std::max(0, _wtoi(argv[++i]));
    } else if (arg == L"--fps" && hasValue) {
      o.exportOptions.fps = naar::platform::toUtf8(argv[++i]);
    } else if (arg == L"--wav" && hasValue) {
      o.exportOptions.wav = naar::platform::toUtf8(argv[++i]);
    } else if (arg == L"--software-decode") {
      o.exportOptions.softwareDecode = true;
    } else if (arg == L"--seconds" && hasValue) {
      o.benchOptions.seconds = std::max(1, _wtoi(argv[++i]));
    } else if (arg == L"--workers" && hasValue) {
      o.benchOptions.workers = std::max(0, _wtoi(argv[++i]));
      o.exportOptions.workers = o.benchOptions.workers;
    } else if (arg == L"--quality" && hasValue) {
      o.benchOptions.videoQuality = std::clamp(_wtoi(argv[++i]), 0, 2);
    } else if (arg == L"--block" && hasValue) {
      o.benchOptions.blockSize = static_cast<std::uint32_t>(std::max(16, _wtoi(argv[++i])));
    } else if (arg == L"--rate" && hasValue) {
      o.benchOptions.sampleRate = static_cast<std::uint32_t>(std::max(8000, _wtoi(argv[++i])));
    } else if (arg == L"--autosave-seconds" && hasValue) {
      o.window.studio.autosaveSeconds = std::max(1, _wtoi(argv[++i]));
    } else if (arg == L"--test-edits" && hasValue) {
      o.window.studio.testEditsMedia = argv[++i];
    } else if (arg == L"--test-ready" && hasValue) {
      o.window.studio.testReady = argv[++i];
    } else if (arg == L"--recover-report" && hasValue) {
      o.window.studio.recoverReport = argv[++i];
    } else if (arg.size() > 5 && arg.ends_with(L".naar")) {
      o.window.studio.openFile = arg;  // projeto aberto pelo Explorer
    } else if (arg == L"--data-dir" && hasValue) {
      o.dataDir = argv[++i];
    } else if (arg == L"--test-crash") {
      o.testCrash = true;
    } else {
      o.unknown += arg + L" ";
    }
  }
  LocalFree(reinterpret_cast<HLOCAL>(argv));
  const naar::ui::StudioOptions& s = o.window.studio;
  o.window.studio.automatic = o.window.measureStartup || o.window.measureIdleSeconds > 0 ||
                              s.measure.seconds > 0 || !s.testEditsMedia.empty() ||
                              !s.recoverReport.empty();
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
  naar::log::info(NAAR_PRODUCT_NAME " {} iniciando ({:.1f} ms desde a criação do processo)",
                  NAAR_VERSION, naar::platform::msSinceProcessStart());
  if (!options.unknown.empty()) {
    naar::log::warn("Argumentos ignorados: {}", naar::platform::toUtf8(options.unknown));
  }

  if (options.testCrash) {
    naar::log::info("--test-crash: provocando falha");
    naar::log::stop();
    naar::platform::triggerTestCrash();
  }

  if (options.exportMode) {
    const int code = naar::ui::runExport(options.exportOptions, dataDir);
    naar::log::info("NAAR encerrando o --export (código {})", code);
    naar::log::stop();
    return code;
  }

  if (!options.soakOptions.projects.empty()) {
    const int code = naar::ui::runSoak(options.soakOptions, dataDir);
    naar::log::info("NAAR encerrando o --soak (código {})", code);
    naar::log::stop();
    return code;
  }

  if (options.bench) {
    const int code = naar::ui::runBench(options.benchOptions, dataDir);
    naar::log::info("NAAR encerrando o --bench (código {})", code);
    naar::log::stop();
    return code;
  }

  // OLE (editores de plugin) é iniciado só ao carregar o primeiro plugin.
  const int exitCode = naar::platform::runMainWindow(instance, options.window);
  naar::log::info("NAAR encerrando (código {})", exitCode);
  naar::log::stop();
  return exitCode;
}
