#include "scanner/scanner.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cwctype>
#include <format>
#include <set>

#include "core/log.h"
#include "platform/win/files.h"
#include "plugins/module_arch.h"
#include "platform/win/paths.h"

namespace naar::scanner {

namespace fs = std::filesystem;

namespace {

// Códigos de saída do naar-scan.exe (scan_main.cpp).
constexpr DWORD kExitOk = 0;
constexpr DWORD kExitFailed = 2;
constexpr DWORD kExitCrashed = 3;

bool hasExtension(const fs::path& p, const wchar_t* wanted) {
  std::wstring ext = p.extension().wstring();
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return ext == wanted;
}

bool hasVst3Extension(const fs::path& p) {
  return hasExtension(p, L".vst3");
}

std::wstring quote(const std::wstring& s) {
  return L"\"" + s + L"\"";
}

// Job que mata o naar-scan.exe se o NAAR fechar no meio da varredura.
HANDLE scanJob() {
  static HANDLE job = [] {
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (j != nullptr) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
      info.BasicLimitInformation.LimitFlags =
          JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
      SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }
    return j;
  }();
  return job;
}

}  // namespace

namespace {

// As pastas Common Files de 64 e de 32 bits, com `sub` no fim.
std::vector<fs::path> commonFolders(const wchar_t* sub) {
  std::vector<fs::path> folders;
  for (const KNOWNFOLDERID& id : {FOLDERID_ProgramFilesCommon, FOLDERID_ProgramFilesCommonX86}) {
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &known))) {
      fs::path folder = fs::path(known) / sub;
      if (std::find(folders.begin(), folders.end(), folder) == folders.end()) {
        folders.push_back(std::move(folder));
      }
    }
    CoTaskMemFree(known);
  }
  return folders;
}

}  // namespace

std::vector<fs::path> defaultVst3Folders() {
  return commonFolders(L"VST3");
}

std::vector<fs::path> findVst3Modules(const std::vector<fs::path>& folders) {
  std::vector<fs::path> modules;
  for (const fs::path& folder : folders) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
      continue;
    }
    auto it =
        fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      const fs::path& p = it->path();
      if (!hasVst3Extension(p)) {
        continue;
      }
      if (it->is_directory(ec)) {
        if (fs::is_directory(p / L"Contents", ec)) {
          modules.push_back(p);
          it.disable_recursion_pending();
        }
      } else if (it->is_regular_file(ec)) {
        modules.push_back(p);
      }
    }
  }
  std::sort(modules.begin(), modules.end());
  return modules;
}

std::vector<fs::path> defaultClapFolders() {
  std::vector<fs::path> folders = commonFolders(L"CLAP");
  PWSTR known = nullptr;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &known))) {
    folders.push_back(fs::path(known) / L"Programs" / L"Common" / L"CLAP");
  }
  CoTaskMemFree(known);
  return folders;
}

std::vector<fs::path> findClapModules(const std::vector<fs::path>& folders) {
  std::vector<fs::path> modules;
  for (const fs::path& folder : folders) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
      continue;
    }
    auto it =
        fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
    for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      if (hasExtension(it->path(), L".clap") && it->is_regular_file(ec)) {
        modules.push_back(it->path());
      }
    }
  }
  std::sort(modules.begin(), modules.end());
  modules.erase(std::unique(modules.begin(), modules.end()), modules.end());
  return modules;
}

std::vector<fs::path> defaultLv2Folders() {
  std::vector<fs::path> folders;
  for (const KNOWNFOLDERID& id : {FOLDERID_ProgramFilesCommon, FOLDERID_RoamingAppData}) {
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &known))) {
      folders.push_back(fs::path(known) / L"LV2");
    }
    CoTaskMemFree(known);
  }
  return folders;
}

std::vector<fs::path> findLv2Bundles(const std::vector<fs::path>& folders) {
  std::vector<fs::path> bundles;
  for (const fs::path& folder : folders) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) {
      continue;
    }
    for (auto it =
             fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
      if (hasExtension(it->path(), L".lv2") && it->is_directory(ec) &&
          fs::is_regular_file(it->path() / L"manifest.ttl", ec)) {
        bundles.push_back(it->path());
      }
    }
  }
  std::sort(bundles.begin(), bundles.end());
  bundles.erase(std::unique(bundles.begin(), bundles.end()), bundles.end());
  return bundles;
}

platform::FileStamp lv2BundleStamp(const fs::path& bundle) {
  platform::FileStamp stamp;
  std::error_code ec;
  for (auto it = fs::directory_iterator(bundle, ec); !ec && it != fs::directory_iterator();
       it.increment(ec)) {
    if (!it->is_regular_file(ec)) {
      continue;
    }
    const platform::FileStamp f = platform::fileStamp(it->path());
    stamp.size += f.size;
    stamp.writeTime = std::max(stamp.writeTime, f.writeTime);
    stamp.exists = stamp.exists || f.exists;
  }
  return stamp;
}

fs::path vst3Binary(const fs::path& module) {
  return plugins::moduleBinary(plugins::PluginFormat::Vst3, module);
}

std::vector<fs::path> defaultOfxFolders() {
  return ofx::pluginFolders();
}

ScanResult scanOutOfProcess(const fs::path& scanExe, const fs::path& module,
                            std::chrono::milliseconds timeout, plugins::PluginFormat format) {
  ScanResult result;
  static std::atomic<std::uint32_t> counter{0};
  wchar_t tempDir[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH, tempDir);
  const fs::path outFile =
      fs::path(tempDir) / std::format(L"naar-scan-{}-{}.json", GetCurrentProcessId(), ++counter);
  const wchar_t* flag = format == plugins::PluginFormat::Clap  ? L" --clap "
                        : format == plugins::PluginFormat::Lv2 ? L" --lv2 "
                        : format == plugins::PluginFormat::Ofx ? L" --ofx "
                                                               : L" --vst3 ";
  std::wstring cmd = quote(scanExe.wstring()) + flag + quote(module.wstring()) + L" --out " +
                     quote(outFile.wstring());

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(scanExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
    result.status = ModuleStatus::Failed;
    result.reason = std::format("não foi possível abrir o {} ({})",
                                platform::toUtf8(scanExe.filename().wstring()), GetLastError());
    return result;
  }
  if (HANDLE job = scanJob()) {
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);

  const DWORD wait = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeout.count()));
  DWORD exitCode = 0;
  if (wait == WAIT_TIMEOUT) {
    TerminateProcess(pi.hProcess, 1);
    WaitForSingleObject(pi.hProcess, 5000);
    result.status = ModuleStatus::Blocked;
    result.reason = std::format("travou: passou de {} s na varredura",
                                static_cast<double>(timeout.count()) / 1000.0);
  } else {
    GetExitCodeProcess(pi.hProcess, &exitCode);
  }
  CloseHandle(pi.hProcess);

  if (result.status != ModuleStatus::Blocked) {
    std::string error;
    const auto text = platform::readFile(outFile);
    const bool ofx = format == plugins::PluginFormat::Ofx;
    const bool parsed = text && (ofx ? parseEffects(*text, result.effects, &error)
                                     : parseDescriptions(*text, result.plugins, &error));
    if (exitCode == kExitOk && parsed &&
        (ofx ? !result.effects.empty() : !result.plugins.empty())) {
      result.status = ModuleStatus::Ok;
    } else if (exitCode == kExitFailed) {
      result.status = ModuleStatus::Failed;
      result.reason = error.empty() ? "o módulo não pôde ser lido" : error;
    } else if (exitCode == kExitCrashed) {
      result.status = ModuleStatus::Blocked;
      result.reason = error.empty() ? "caiu na varredura" : "caiu na varredura: " + error;
    } else {
      result.status = ModuleStatus::Blocked;
      result.reason = std::format("o processo de varredura caiu (código 0x{:08X})", exitCode);
    }
    if (result.status != ModuleStatus::Ok) {
      result.plugins.clear();
      result.effects.clear();
    }
  }
  std::error_code ec;
  fs::remove(outFile, ec);
  return result;
}

Scanner::Scanner(ScanConfig config) : config_(std::move(config)) {}

Scanner::~Scanner() {
  cancel();
  if (thread_.joinable()) {
    thread_.join();
  }
}

bool Scanner::loadCache() {
  PluginCache loaded;
  const bool ok = scanner::loadCache(config_.cacheFile, loaded);
  if (ok) {
    std::lock_guard lock(mutex_);
    cache_ = std::move(loaded);
    ++version_;
  }
  return ok;
}

PluginCache Scanner::snapshot() const {
  std::lock_guard lock(mutex_);
  return cache_;
}

void Scanner::forget(const std::string& path) {
  {
    std::lock_guard lock(mutex_);
    cache_.remove(path);
  }
  ++version_;
}

std::string Scanner::currentModule() const {
  std::lock_guard lock(mutex_);
  return current_;
}

void Scanner::cancel() {
  cancel_ = true;
}

void Scanner::notify() {
  ++version_;
  if (onChange_) {
    onChange_();
  }
}

void Scanner::startBackground(bool rescanAll, std::function<void()> onChange) {
  if (scanning_.exchange(true)) {
    return;
  }
  if (thread_.joinable()) {
    thread_.join();
  }
  onChange_ = std::move(onChange);
  cancel_ = false;
  thread_ = std::thread([this, rescanAll] {
    log::setThreadName("scan");
    run(rescanAll);
  });
}

void Scanner::scanNow(bool rescanAll) {
  if (scanning_.exchange(true)) {
    return;
  }
  cancel_ = false;
  run(rescanAll);
}

void Scanner::run(bool rescanAll) {
  const auto t0 = std::chrono::steady_clock::now();
  // VST3, CLAP, LV2 e OFX na mesma lista; o formato vai junto de cada módulo.
  struct Found {
    fs::path module;
    plugins::PluginFormat format;
  };
  std::vector<Found> modules;
  for (fs::path& m : findVst3Modules(config_.vst3Folders)) {
    modules.push_back({std::move(m), plugins::PluginFormat::Vst3});
  }
  for (fs::path& m : findClapModules(config_.clapFolders)) {
    modules.push_back({std::move(m), plugins::PluginFormat::Clap});
  }
  for (fs::path& m : findLv2Bundles(config_.lv2Folders)) {
    modules.push_back({std::move(m), plugins::PluginFormat::Lv2});
  }
  for (fs::path& m : ofx::findBinaries(config_.ofxFolders)) {
    modules.push_back({std::move(m), plugins::PluginFormat::Ofx});
  }

  // Primeiro passo: o que mudou desde o cache.
  struct Work {
    fs::path module;
    plugins::PluginFormat format;
    std::string path;
    platform::FileStamp stamp;
    bool x86 = false;  // só existe em 32 bits: lido pelo naar-scan32.exe
  };
  std::vector<Work> work;
  std::set<std::string> present;
  {
    std::lock_guard lock(mutex_);
    for (const Found& f : modules) {
      const bool lv2 = f.format == plugins::PluginFormat::Lv2;
      const fs::path binary =
          f.format == plugins::PluginFormat::Vst3 ? vst3Binary(f.module) : f.module;
      Work w{f.module, f.format, platform::toUtf8(f.module.wstring()),
             lv2 ? lv2BundleStamp(f.module) : platform::fileStamp(binary),
             f.format != plugins::PluginFormat::Ofx && !lv2 &&
                 plugins::isModule32(f.format, f.module)};
      present.insert(w.path);
      const ModuleEntry* cached = cache_.find(w.path);
      if (!rescanAll && cached != nullptr && cached->size == w.stamp.size &&
          cached->writeTime == w.stamp.writeTime) {
        continue;
      }
      work.push_back(std::move(w));
    }
    // Módulos que sumiram do disco saem do cache.
    const std::size_t before = cache_.modules.size();
    std::erase_if(cache_.modules, [&](const ModuleEntry& e) {
      return (e.format == plugins::PluginFormat::Vst3 || e.format == plugins::PluginFormat::Clap ||
              e.format == plugins::PluginFormat::Lv2 || e.format == plugins::PluginFormat::Ofx) &&
             present.count(e.path) == 0;
    });
    if (cache_.modules.size() != before) {
      ++version_;
    }
  }
  total_ = static_cast<std::uint32_t>(work.size());
  done_ = 0;
  if (!work.empty()) {
    log::info("Varredura: {} de {} módulos VST3, CLAP, LV2 e OFX novos ou alterados", work.size(),
              modules.size());
  }

  std::uint32_t sinceSave = 0;
  for (const Work& w : work) {
    if (cancel_) {
      break;
    }
    {
      std::lock_guard lock(mutex_);
      current_ = platform::toUtf8(w.module.filename().wstring());
    }
    notify();
    ModuleEntry entry;
    entry.format = w.format;
    entry.path = w.path;
    entry.size = w.stamp.size;
    entry.writeTime = w.stamp.writeTime;
    if (w.format == plugins::PluginFormat::Vst3 && readModuleInfo(w.module, entry.plugins)) {
      entry.source = "moduleinfo";
    } else {
      entry.plugins.clear();
      ++spawned_;
      const fs::path scanExe = !w.x86 ? config_.scanExe
                               : !config_.scanExe32.empty()
                                   ? config_.scanExe32
                                   : config_.scanExe.parent_path() / L"naar-scan32.exe";
      ScanResult r = scanOutOfProcess(scanExe, w.module, config_.timeout, w.format);
      entry.status = r.status;
      entry.reason = std::move(r.reason);
      entry.plugins = std::move(r.plugins);
      entry.effects = std::move(r.effects);
      entry.source = "scan";
      if (entry.status == ModuleStatus::Blocked) {
        log::warn("Varredura: \"{}\" foi para a lista de bloqueio: {}", w.path, entry.reason);
      } else if (entry.status == ModuleStatus::Failed) {
        log::warn("Varredura: \"{}\" falhou: {}", w.path, entry.reason);
      }
    }
    {
      std::lock_guard lock(mutex_);
      cache_.put(std::move(entry));
    }
    ++done_;
    if (++sinceSave >= 10) {
      sinceSave = 0;
      saveCache(config_.cacheFile, snapshot());
    }
    notify();
  }
  {
    std::lock_guard lock(mutex_);
    current_.clear();
  }
  // Grava sempre: a primeira abertura cria o arquivo mesmo sem plugins.
  if (!saveCache(config_.cacheFile, snapshot())) {
    log::error("Não foi possível gravar o cache de plugins em {}",
               platform::toUtf8(config_.cacheFile.wstring()));
  }
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  log::info("Varredura terminada em {:.0f} ms: {} módulos conferidos, {} varridos, {} processos",
            ms, modules.size(), done_.load(), spawned_.load());
  scanning_ = false;
  notify();
}

}  // namespace naar::scanner
