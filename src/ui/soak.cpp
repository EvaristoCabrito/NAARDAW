#include "ui/soak.h"

#include <windows.h>
#include <ole2.h>
#include <yyjson.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/log.h"
#include "platform/win/d3d11_device.h"
#include "platform/win/files.h"
#include "platform/win/null_audio_device.h"
#include "platform/win/paths.h"
#include "platform/win/process_stats.h"
#include "ui/session.h"

namespace naar::ui {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr double kMb = 1024.0 * 1024.0;

struct Sample {
  double minutes = 0.0;
  int cycle = 0;
  std::string project;
  double privateMb = 0.0;
  double workingSetMb = 0.0;
  // Desde a amostra anterior: os quadros da troca de projeto entram na
  // primeira amostra do seguinte.
  std::uint64_t videoPresented = 0;
  std::uint64_t videoDropped = 0;
  double machineCpuPercent = 0.0;  // todos os programas
};

struct Totals {
  std::uint64_t videoPresented = 0;
  std::uint64_t videoDropped = 0;
  std::uint64_t diskUnderruns = 0;
  std::uint64_t nonFiniteBlocks = 0;
  std::uint64_t pluginCrashes = 0;
  std::uint64_t opens = 0;
};

double median(std::vector<double> v) {
  if (v.empty()) {
    return 0.0;
  }
  std::sort(v.begin(), v.end());
  const std::size_t n = v.size();
  return n % 2 == 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

// Mediana da memória privada de um projeto numa volta.
double cycleMedian(const std::vector<Sample>& samples, const std::string& project, int cycle) {
  std::vector<double> v;
  for (const Sample& s : samples) {
    if (s.cycle == cycle && s.project == project) {
      v.push_back(s.privateMb);
    }
  }
  return median(std::move(v));
}

struct ProjectGrowth {
  int referenceCycle = 0;
  int finalCycle = 0;
  double referenceMb = 0.0;
  double finalMb = 0.0;
};

struct Growth {
  double worstPercent = 0.0;
  std::vector<std::pair<std::string, ProjectGrowth>> perProject;  // na ordem dos projetos
};

// Por projeto: a segunda volta dele (a primeira aquece) contra a última em
// que ele tocou. Com menos de três voltas, a primeira é a referência.
Growth computeGrowth(const std::vector<Sample>& samples, const std::vector<std::string>& names) {
  Growth g;
  for (const std::string& name : names) {
    int last = -1;
    for (const Sample& s : samples) {
      if (s.project == name) {
        last = std::max(last, s.cycle);
      }
    }
    if (last < 0) {
      continue;
    }
    ProjectGrowth p;
    p.referenceCycle = last >= 2 ? 1 : 0;
    p.finalCycle = last;
    p.referenceMb = cycleMedian(samples, name, p.referenceCycle);
    p.finalMb = cycleMedian(samples, name, p.finalCycle);
    if (p.referenceMb > 0.0 && p.finalMb > 0.0) {
      g.worstPercent = std::max(g.worstPercent, (p.finalMb / p.referenceMb - 1.0) * 100.0);
    }
    g.perProject.emplace_back(name, p);
  }
  return g;
}

bool writeReport(const fs::path& out, const SoakOptions& options,
                 const std::vector<std::string>& names, const std::vector<Sample>& samples,
                 const Totals& totals, int cycles, double elapsedHours, bool completed) {
  const Growth g = computeGrowth(samples, names);
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_bool(doc, root, "completed", completed);
  yyjson_mut_obj_add_real(doc, root, "hours_requested", options.hours);
  yyjson_mut_obj_add_real(doc, root, "hours_played", elapsedHours);
  yyjson_mut_obj_add_real(doc, root, "minutes_each", options.minutesEach);
  yyjson_mut_obj_add_int(doc, root, "cycles", cycles);
  yyjson_mut_obj_add_uint(doc, root, "project_opens", totals.opens);
  yyjson_mut_obj_add_uint(doc, root, "video_presented_frames", totals.videoPresented);
  yyjson_mut_obj_add_uint(doc, root, "video_dropped_frames", totals.videoDropped);
  yyjson_mut_obj_add_uint(doc, root, "disk_underruns", totals.diskUnderruns);
  yyjson_mut_obj_add_uint(doc, root, "nonfinite_blocks", totals.nonFiniteBlocks);
  yyjson_mut_obj_add_uint(doc, root, "plugin_crashes", totals.pluginCrashes);
  yyjson_mut_obj_add_real(doc, root, "ram_growth_percent", g.worstPercent);
  yyjson_mut_val* projects = yyjson_mut_obj_add_obj(doc, root, "projects");
  for (const auto& [name, pg] : g.perProject) {
    yyjson_mut_val* p = yyjson_mut_obj_add_obj(doc, projects, name.c_str());
    yyjson_mut_obj_add_int(doc, p, "reference_cycle", pg.referenceCycle + 1);
    yyjson_mut_obj_add_int(doc, p, "final_cycle", pg.finalCycle + 1);
    yyjson_mut_obj_add_real(doc, p, "reference_private_mb", pg.referenceMb);
    yyjson_mut_obj_add_real(doc, p, "final_private_mb", pg.finalMb);
  }
  double maxPrivate = 0.0;
  yyjson_mut_val* list = yyjson_mut_obj_add_arr(doc, root, "samples");
  for (const Sample& s : samples) {
    maxPrivate = std::max(maxPrivate, s.privateMb);
    yyjson_mut_val* item = yyjson_mut_arr_add_obj(doc, list);
    yyjson_mut_obj_add_real(doc, item, "minutes", s.minutes);
    yyjson_mut_obj_add_int(doc, item, "cycle", s.cycle);
    yyjson_mut_obj_add_strcpy(doc, item, "project", s.project.c_str());
    yyjson_mut_obj_add_real(doc, item, "private_mb", s.privateMb);
    yyjson_mut_obj_add_real(doc, item, "working_set_mb", s.workingSetMb);
    yyjson_mut_obj_add_uint(doc, item, "video_presented_frames", s.videoPresented);
    yyjson_mut_obj_add_uint(doc, item, "video_dropped_frames", s.videoDropped);
    yyjson_mut_obj_add_real(doc, item, "machine_cpu_percent", s.machineCpuPercent);
  }
  yyjson_mut_obj_add_real(doc, root, "max_private_mb", maxPrivate);
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  const bool ok = text != nullptr && platform::writeFileAtomic(out, std::string_view(text, len));
  std::free(text);
  yyjson_mut_doc_free(doc);
  return ok;
}

// Fim do último clip do projeto (o laço vai de 0 até ele).
Flicks projectEnd(const model::Project& project) {
  Flicks end = 0;
  for (const model::Track& t : project.tracks) {
    for (const model::Clip& c : t.clips) {
      end = std::max(end, c.end());
    }
  }
  return end;
}

std::uint64_t crashedSlots(const Session& session) {
  std::uint64_t n = 0;
  for (const model::Track& t : session.project().tracks) {
    for (const model::PluginSlot& s : t.inserts) {
      n += session.slotCrashed(s.id) ? 1 : 0;
    }
  }
  return n;
}

}  // namespace

int runSoak(const SoakOptions& options, const fs::path& dataDir) {
  if (options.projects.empty()) {
    log::error("--soak: nenhum projeto (--soak-project)");
    return 2;
  }
  const bool ole = SUCCEEDED(OleInitialize(nullptr));  // plugins dos projetos
  int exitCode = 0;
  std::vector<std::string> names;
  names.reserve(options.projects.size());
  for (const fs::path& p : options.projects) {
    names.push_back(platform::toUtf8(p.filename().wstring()));
  }
  const fs::path out = options.out.empty() ? dataDir / L"soak.json" : options.out;
  {
    std::unique_ptr<platform::IAudioDevice> device = platform::createNullAudioDevice();
    platform::AudioDeviceConfig config;
    config.sampleRate = 48000;
    config.blockSize = 128;
    std::string error;
    if (!device->open(config, &error)) {
      log::error("--soak: {}", error);
      exitCode = 3;
    }
    platform::GraphicsDevice gfx;
    bool gfxReady = false;
    std::vector<Sample> samples;
    Totals totals;
    const auto start = Clock::now();
    const auto end = start + std::chrono::duration_cast<Clock::duration>(
                                 std::chrono::duration<double>(options.hours * 3600.0));
    const auto sampleEvery = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(std::max(1.0, options.sampleSeconds)));
    const auto each = std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(std::max(0.1, options.minutesEach) * 60.0));
    auto nextSample = start;
    platform::SystemCpuSample lastCpu = platform::sampleSystemCpu();
    std::uint64_t sampledPresented = 0;
    std::uint64_t sampledDropped = 0;
    int cycle = 0;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    const auto elapsedHours = [&] {
      return std::chrono::duration<double>(Clock::now() - start).count() / 3600.0;
    };
    while (exitCode == 0 && Clock::now() < end) {
      for (std::size_t i = 0; i < options.projects.size() && exitCode == 0 && Clock::now() < end;
           ++i) {
        Session session(dataDir, nullptr, nullptr, [] { return true; }, [] {});
        if (!session.open(options.projects[i], &error)) {
          log::error("--soak: {} não abriu: {}", names[i], error);
          exitCode = 2;
          break;
        }
        ++totals.opens;
        const bool video = session.hasVideo();
        if (video && !gfxReady) {
          gfxReady = gfx.create();
          if (!gfxReady) {
            log::error("--soak: sem Direct3D 11 para o vídeo");
            exitCode = 5;
            break;
          }
        }
        if (video) {
          session.setGraphics(&gfx);
        }
        session.prepareAudio(device->format().sampleRate, device->format().maxBlock, -1);
        session.engine().setStreaming(true);
        if (!device->start(&session.engine(), &error)) {
          log::error("--soak: {}", error);
          exitCode = 3;
          break;
        }
        if (const Flicks last = projectEnd(session.project()); last > 0) {
          session.setLoop({true, 0, last});
        }
        session.locate(0);
        session.play();
        const std::uint64_t underrunsBefore = session.engine().diskUnderruns();
        const std::uint64_t nonFiniteBefore = session.engine().nonFiniteBlocks();
        session.video().resetStats();
        const auto stop = std::min(end, Clock::now() + each);
        // Com vídeo: 60 Hz, como o vsync da janela; sem: 30 Hz (seção 10).
        const auto period = std::chrono::nanoseconds(video ? 1'000'000'000 / 60 : 33'000'000);
        for (auto next = Clock::now(); Clock::now() < stop;) {
          next += period;
          session.tick();
          if (video) {
            const std::int64_t vblank =
                std::chrono::duration_cast<std::chrono::nanoseconds>(next.time_since_epoch())
                    .count();
            session.video().present(session.audibleTime(vblank), session.videoRolling());
          }
          if (Clock::now() >= nextSample) {
            nextSample += sampleEvery;
            const platform::ProcessSample ps = platform::sampleProcess();
            Sample s;
            s.minutes = std::chrono::duration<double>(Clock::now() - start).count() / 60.0;
            s.cycle = cycle;
            s.project = names[i];
            s.privateMb = static_cast<double>(ps.privateBytes) / kMb;
            s.workingSetMb = static_cast<double>(ps.workingSetBytes) / kMb;
            const video::VideoPlayer::Stats now = session.video().stats();
            Totals soFar = totals;  // com a sessão atual, que só entra no total ao fechar
            soFar.videoPresented += now.presented;
            soFar.videoDropped += now.dropped;
            s.videoPresented = soFar.videoPresented - sampledPresented;
            s.videoDropped = soFar.videoDropped - sampledDropped;
            sampledPresented = soFar.videoPresented;
            sampledDropped = soFar.videoDropped;
            const platform::SystemCpuSample cpu = platform::sampleSystemCpu();
            s.machineCpuPercent = platform::systemCpuPercentBetween(lastCpu, cpu);
            lastCpu = cpu;
            samples.push_back(s);
            if (!writeReport(out, options, names, samples, soFar, cycle + 1, elapsedHours(),
                             false)) {
              log::error("--soak: não foi possível gravar {}", platform::toUtf8(out.wstring()));
              exitCode = 4;
              break;
            }
          }
          const auto left = next - Clock::now();
          if (left.count() > 0 && timer != nullptr) {
            LARGE_INTEGER due;
            due.QuadPart =
                -std::chrono::duration_cast<std::chrono::nanoseconds>(left).count() / 100;
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 1000);
          } else if (left.count() > 0) {
            std::this_thread::sleep_for(left);
          }
        }
        const video::VideoPlayer::Stats vs = session.video().stats();
        totals.videoPresented += vs.presented;
        totals.videoDropped += vs.dropped;
        totals.diskUnderruns += session.engine().diskUnderruns() - underrunsBefore;
        totals.nonFiniteBlocks += session.engine().nonFiniteBlocks() - nonFiniteBefore;
        totals.pluginCrashes += crashedSlots(session);
        session.stop();
        device->stop();
        session.engine().setStreaming(false);
        session.shutdown();
        log::info("--soak: volta {}, {} tocado; RAM privada {:.1f} MB", cycle + 1, names[i],
                  samples.empty() ? 0.0 : samples.back().privateMb);
      }
      ++cycle;
    }
    if (timer != nullptr) {
      CloseHandle(timer);
    }
    if (exitCode == 0 || exitCode == 4) {
      const bool completed = exitCode == 0;
      if (!writeReport(out, options, names, samples, totals, cycle, elapsedHours(), completed)) {
        exitCode = 4;
      }
      const Growth g = computeGrowth(samples, names);
      log::info(
          "--soak: {:.2f} h, {} voltas, RAM {:+.1f}%, {} queda(s) de plugin, {} quadro(s) "
          "perdido(s)",
          elapsedHours(), cycle, g.worstPercent, totals.pluginCrashes, totals.videoDropped);
    }
    device.reset();
    gfx.reset();
  }
  if (ole) {
    OleUninitialize();
  }
  return exitCode;
}

}  // namespace naar::ui
