#include "ui/bench.h"

#include <windows.h>
#include <ole2.h>
#include <yyjson.h>

#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "core/log.h"
#include "platform/win/files.h"
#include "platform/win/null_audio_device.h"
#include "platform/win/paths.h"
#include "platform/win/process_stats.h"
#include "ui/session.h"

namespace naar::ui {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

int runBench(const BenchOptions& options, const fs::path& dataDir) {
  const bool ole = SUCCEEDED(OleInitialize(nullptr));  // plugins do projeto, se houver
  int exitCode = 0;
  {
    Session session(dataDir, nullptr, nullptr, [] { return true; }, [] {});
    std::string error;
    const auto t0 = Clock::now();
    if (!session.open(options.project, &error)) {
      log::error("--bench: o projeto não abriu: {}", error);
      exitCode = 2;
    }
    const double loadMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();

    std::unique_ptr<platform::IAudioDevice> device = platform::createNullAudioDevice();
    platform::AudioDeviceConfig config;
    config.sampleRate = options.sampleRate;
    config.blockSize = options.blockSize;
    if (exitCode == 0 && !device->open(config, &error)) {
      log::error("--bench: {}", error);
      exitCode = 3;
    }
    std::size_t clips = 0;
    for (const model::Track& t : session.project().tracks) {
      clips += t.clips.size();
    }
    double prepareMs = 0.0;
    double playedSeconds = 0.0;
    audio::Engine::LoadStats load;
    platform::CpuUsage cpu;
    platform::ProcessSample end;
    if (exitCode == 0) {
      const auto t1 = Clock::now();
      session.prepareAudio(device->format().sampleRate, device->format().maxBlock, options.workers);
      prepareMs = std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
      session.engine().setStreaming(true);
      if (!device->start(&session.engine(), &error)) {
        log::error("--bench: {}", error);
        exitCode = 3;
      }
    }
    if (exitCode == 0) {
      session.locate(0);
      session.play();
      // Espera a pré-carga do disco antes de medir: o critério é tocar, não abrir.
      const auto waitUntil = Clock::now() + std::chrono::seconds(10);
      while (session.engine().waiting() && Clock::now() < waitUntil) {
        session.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      session.engine().resetLoadStats();
      device->stats().reset();
      const std::uint64_t underrunsBefore = session.engine().diskUnderruns();
      const platform::ProcessSample start = platform::sampleProcess();
      const auto playStart = Clock::now();
      const auto playEnd = playStart + std::chrono::seconds(options.seconds);
      while (Clock::now() < playEnd) {
        session.tick();  // grafos devolvidos, como a interface faria
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
      }
      playedSeconds = std::chrono::duration<double>(Clock::now() - playStart).count();
      load = session.engine().loadStats();
      end = platform::sampleProcess();
      cpu = platform::cpuUsageBetween(start, end);
      session.stop();
      device->stop();
      session.engine().setStreaming(false);
      const std::uint64_t diskUnderruns = session.engine().diskUnderruns() - underrunsBefore;

      yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
      yyjson_mut_val* root = yyjson_mut_obj(doc);
      yyjson_mut_doc_set_root(doc, root);
      const std::string projectName = platform::toUtf8(options.project.filename().wstring());
      yyjson_mut_obj_add_strcpy(doc, root, "bench_project", projectName.c_str());
      yyjson_mut_obj_add_real(doc, root, "bench_seconds", playedSeconds);
      yyjson_mut_obj_add_uint(doc, root, "sample_rate", device->format().sampleRate);
      yyjson_mut_obj_add_uint(doc, root, "block_size", device->format().maxBlock);
      yyjson_mut_obj_add_uint(doc, root, "tracks", session.project().tracks.size());
      yyjson_mut_obj_add_uint(doc, root, "clips", clips);
      yyjson_mut_obj_add_real(doc, root, "project_load_ms", loadMs);
      yyjson_mut_obj_add_real(doc, root, "audio_prepare_ms", prepareMs);
      yyjson_mut_obj_add_uint(doc, root, "callback_blocks", load.blocks);
      yyjson_mut_obj_add_real(doc, root, "callback_load_p50_percent", load.p50);
      yyjson_mut_obj_add_real(doc, root, "callback_load_p99_percent", load.p99);
      yyjson_mut_obj_add_real(doc, root, "callback_load_max_percent", load.max);
      yyjson_mut_obj_add_uint(doc, root, "callback_overloads", device->stats().overloads.load());
      yyjson_mut_obj_add_uint(doc, root, "late_blocks", device->stats().underruns.load());
      yyjson_mut_obj_add_uint(doc, root, "disk_underruns", diskUnderruns);
      yyjson_mut_obj_add_uint(doc, root, "nonfinite_blocks", session.engine().nonFiniteBlocks());
      yyjson_mut_obj_add_real(doc, root, "process_cpu_percent_machine", cpu.percentOfMachine);
      yyjson_mut_obj_add_real(doc, root, "process_cpu_percent_one_core", cpu.percentOfOneCore);
      yyjson_mut_obj_add_real(doc, root, "working_set_mb",
                              static_cast<double>(end.workingSetBytes) / (1024.0 * 1024.0));
      yyjson_mut_obj_add_real(doc, root, "private_mb",
                              static_cast<double>(end.privateBytes) / (1024.0 * 1024.0));
      yyjson_mut_obj_add_uint(doc, root, "logical_processors", platform::logicalProcessorCount());
      yyjson_mut_obj_add_int(doc, root, "engine_workers", session.engine().workerThreads());
      std::size_t len = 0;
      char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
      const fs::path out = options.out.empty() ? dataDir / L"bench.json" : options.out;
      if (text == nullptr || !platform::writeFileAtomic(out, std::string_view(text, len))) {
        log::error("--bench: não foi possível gravar {}", platform::toUtf8(out.wstring()));
        exitCode = 4;
      }
      std::free(text);
      yyjson_mut_doc_free(doc);
      log::info("--bench {}: carga p50 {:.1f}% p99 {:.1f}% máx {:.1f}%, disco atrasou {} vez(es)",
                projectName, load.p50, load.p99, load.max, diskUnderruns);
    }
    device.reset();
    session.shutdown();
  }
  if (ole) {
    OleUninitialize();
  }
  return exitCode;
}

}  // namespace naar::ui
