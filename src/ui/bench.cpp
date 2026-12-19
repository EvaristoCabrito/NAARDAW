#include "ui/bench.h"

#include <windows.h>
#include <ole2.h>
#include <yyjson.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>

#include "core/log.h"
#include "platform/win/files.h"
#include "platform/win/d3d11_device.h"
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
    // Vídeo: o mesmo dispositivo que a janela criaria, sem cadeia de troca.
    platform::GraphicsDevice gfx;
    const bool video = exitCode == 0 && session.hasVideo();
    if (video) {
      if (gfx.create()) {
        session.setGraphics(&gfx);
        session.video().setQuality(static_cast<video::Quality>(options.videoQuality));
      } else {
        log::error("--bench: sem Direct3D 11 para o vídeo");
        exitCode = 5;
      }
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
      if (video) {
        // Como na interface: parado no cursor, o quadro dele e os seguintes
        // já estão decodificados quando o play chega.
        const Flicks lastAhead = framesToFlicks(video::VideoPlayer::kReadAhead - 1,
                                                session.project().settings.frameRate);
        const auto videoUntil = Clock::now() + std::chrono::seconds(10);
        while (!(session.video().ready(0) && session.video().ready(lastAhead)) &&
               Clock::now() < videoUntil) {
          session.tick();
          session.video().present(0, false);
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
      }
      session.play();
      // Espera a pré-carga do disco antes de medir: o critério é tocar, não abrir.
      const auto waitUntil = Clock::now() + std::chrono::seconds(10);
      while (session.engine().waiting() && Clock::now() < waitUntil) {
        session.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      session.engine().resetLoadStats();
      device->stats().reset();
      session.video().resetStats();
      const std::uint64_t underrunsBefore = session.engine().diskUnderruns();
      const platform::ProcessSample start = platform::sampleProcess();
      const auto playStart = Clock::now();
      const auto playEnd = playStart + std::chrono::seconds(options.seconds);
      // Com vídeo: 60 Hz, como o vsync da janela; sem: 30 Hz (seção 10).
      const auto period = std::chrono::nanoseconds(video ? 1'000'000'000 / 60 : 33'000'000);
      HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_ALL_ACCESS);
      std::uint64_t frames = 0;
      std::uint64_t pending = 0;
      int maxDecoders = 0;
      int hardwareDecoders = 0;
      std::uint64_t cacheBytes = 0;
      std::uint64_t cacheBudget = 0;
      // Quadros da grade do projeto que nenhum vsync mostrou (o relógio andou
      // dois quadros entre dois vsyncs), mesmo estando no cache.
      std::uint64_t skipped = 0;
      std::int64_t lastFrame = -1;
      for (auto next = playStart; Clock::now() < playEnd;) {
        next += period;
        session.tick();  // grafos devolvidos, como a interface faria
        if (video) {
          // O quadro do "vblank" agendado, como a janela faz com o do DWM.
          const std::int64_t vblank =
              std::chrono::duration_cast<std::chrono::nanoseconds>(next.time_since_epoch()).count();
          const video::VideoPlayer::Picture pic =
              session.video().present(session.audibleTime(vblank), session.videoRolling());
          if (lastFrame >= 0 && pic.projectFrame > lastFrame + 1) {
            skipped += static_cast<std::uint64_t>(pic.projectFrame - lastFrame - 1);
          }
          lastFrame = pic.projectFrame;
          const video::VideoPlayer::Stats vs = session.video().stats();
          ++frames;
          pending += static_cast<std::uint64_t>(vs.pending);
          maxDecoders = std::max(maxDecoders, vs.decoders);
          hardwareDecoders = std::max(hardwareDecoders, vs.hardwareDecoders);
          cacheBytes = std::max(cacheBytes, vs.cacheBytes);
          cacheBudget = vs.cacheBudget;
        }
        const auto left = next - Clock::now();
        if (left.count() > 0) {
          if (timer != nullptr) {
            LARGE_INTEGER due;
            due.QuadPart =
                -std::chrono::duration_cast<std::chrono::nanoseconds>(left).count() / 100;
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
          } else {
            std::this_thread::sleep_for(left);
          }
        }
      }
      if (timer != nullptr) {
        CloseHandle(timer);
      }
      const video::VideoPlayer::Stats videoStats = session.video().stats();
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
      if (video) {
        constexpr double kMb = 1024.0 * 1024.0;
        yyjson_mut_obj_add_int(doc, root, "video_quality", options.videoQuality);
        yyjson_mut_obj_add_uint(doc, root, "video_ui_frames", frames);
        yyjson_mut_obj_add_uint(doc, root, "video_presented_frames", videoStats.presented);
        yyjson_mut_obj_add_uint(doc, root, "video_dropped_frames", videoStats.dropped);
        yyjson_mut_obj_add_uint(doc, root, "video_skipped_frames", skipped);
        yyjson_mut_obj_add_int(doc, root, "video_decoders_max", maxDecoders);
        yyjson_mut_obj_add_int(doc, root, "video_hardware_decoders", hardwareDecoders);
        yyjson_mut_obj_add_real(
            doc, root, "video_pending_mean",
            frames > 0 ? static_cast<double>(pending) / static_cast<double>(frames) : 0.0);
        yyjson_mut_obj_add_real(doc, root, "video_cache_mb", static_cast<double>(cacheBytes) / kMb);
        yyjson_mut_obj_add_real(doc, root, "video_cache_budget_mb",
                                static_cast<double>(cacheBudget) / kMb);
        yyjson_mut_obj_add_strcpy(doc, root, "video_gpu", gfx.adapterName().c_str());
        // Critério 4 da etapa 6: CPU numa máquina de 6 núcleos.
        yyjson_mut_obj_add_real(doc, root, "process_cpu_percent_6_cores",
                                cpu.percentOfOneCore / 6.0);
        log::info("--bench {}: vídeo {} quadros, {} perdidos, {} decodificador(es) pela GPU",
                  projectName, videoStats.presented, videoStats.dropped, hardwareDecoders);
      }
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
    gfx.reset();
  }
  if (ole) {
    OleUninitialize();
  }
  return exitCode;
}

}  // namespace naar::ui
