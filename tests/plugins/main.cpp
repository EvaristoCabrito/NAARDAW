// Testes com os plugins de teste (VST3 e CLAP): host, editor, trilha de teste e varredura.

#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest/doctest.h>

#include <windows.h>
#include <ole2.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <string>

#include "core/log.h"
#include "core/rt_check.h"
#include "platform/win/paths.h"
#include "platform/win/rt_check_win.h"
#include "plugins/clap/clap_instance.h"
#include "plugins/vst3/vst3_instance.h"
#include "test_support.h"

namespace naartest {

namespace {

std::atomic<std::uint64_t> gViolations{0};

void countViolation(naar::rt::Violation, const char*) noexcept {
  gViolations.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

std::filesystem::path pluginDir() {
  return std::filesystem::path(NAAR_TEST_VST3_DIR);
}

std::filesystem::path pluginBundle(const char* name) {
  return pluginDir() / (std::string(name) + ".vst3");
}

std::filesystem::path scanExe() {
  return std::filesystem::path(NAAR_SCAN_EXE);
}

std::unique_ptr<naar::plugins::IPluginInstance> loadTestPlugin(const char* name) {
  std::vector<naar::plugins::PluginDescription> list;
  std::string error;
  const std::string path = naar::platform::toUtf8(pluginBundle(name).wstring());
  if (!naar::plugins::vst3::describeModule(path, true, list, &error) || list.empty()) {
    FAIL("describeModule(" << name << "): " << error);
    return nullptr;
  }
  auto instance = naar::plugins::createPluginInstance(list.front(), &error);
  if (instance == nullptr) {
    FAIL("createPluginInstance(" << name << "): " << error);
  }
  return instance;
}

std::filesystem::path clapPluginDir() {
  return std::filesystem::path(NAAR_TEST_CLAP_DIR);
}

std::filesystem::path clapPluginFile(const char* name) {
  return clapPluginDir() / (std::string(name) + ".clap");
}

naar::plugins::PluginDescription testClapDescription(const char* name) {
  std::vector<naar::plugins::PluginDescription> list;
  std::string error;
  const std::string path = naar::platform::toUtf8(clapPluginFile(name).wstring());
  if (!naar::plugins::clap::describeModule(path, true, list, &error) || list.empty()) {
    FAIL("describeModule(" << name << ".clap): " << error);
  }
  return list.front();
}

std::unique_ptr<naar::plugins::IPluginInstance> loadTestClap(const char* name) {
  std::string error;
  auto instance = naar::plugins::createPluginInstance(testClapDescription(name), &error);
  if (instance == nullptr) {
    FAIL("createPluginInstance(" << name << ".clap): " << error);
  }
  return instance;
}

std::uint64_t realtimeViolations() {
  return gViolations.load();
}

TempDir::TempDir(const char* tag) {
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  path_ = std::filesystem::temp_directory_path() /
          (std::string("naar-teste-") + tag + "-" + std::to_string(GetCurrentProcessId()) + "-" +
           std::to_string(stamp));
  std::filesystem::create_directories(path_);
}

TempDir::~TempDir() {
  std::error_code ec;
  std::filesystem::remove_all(path_, ec);
}

}  // namespace naartest

int main(int argc, char** argv) {
  int result = 1;
  OleInitialize(nullptr);
  try {
    naar::log::Config config;
    config.dir = std::filesystem::temp_directory_path() / L"naar-teste-logs";
    naar::log::start(config);
    // Em Debug o verificador conta as violações em vez de derrubar o processo.
    naar::platform::installRealtimeChecks();
    naar::rt::setViolationHandler(&naartest::countViolation);

    doctest::Context context(argc, argv);
    result = context.run();
    naar::log::stop();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "exceção fora dos testes: %s\n", e.what());
  }
  OleUninitialize();
  return result;
}
