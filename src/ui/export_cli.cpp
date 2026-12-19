#include "ui/export_cli.h"

#include <windows.h>
#include <ole2.h>
#include <yyjson.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>

#include "core/log.h"
#include "platform/win/d3d11_device.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"
#include "render/encoders.h"
#include "render/presets.h"
#include "ui/session.h"

namespace naar::ui {

namespace fs = std::filesystem;

namespace {

Flicks seconds(double s) {
  return static_cast<Flicks>(std::llround(s * static_cast<double>(kFlicksPerSecond)));
}

bool writeReport(const fs::path& file, const render::Exporter::Result& r,
                 const render::PresetInfo& preset) {
  yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
  yyjson_mut_val* root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "preset", preset.key);
  yyjson_mut_obj_add_bool(doc, root, "ok", r.ok);
  yyjson_mut_obj_add_strcpy(doc, root, "error", r.error.c_str());
  yyjson_mut_obj_add_real(doc, root, "export_seconds", r.seconds);
  yyjson_mut_obj_add_real(doc, root, "media_seconds", r.mediaSeconds);
  yyjson_mut_obj_add_real(doc, root, "speed_x_realtime",
                          r.seconds > 0.0 ? r.mediaSeconds / r.seconds : 0.0);
  yyjson_mut_obj_add_uint(doc, root, "sample_rate", static_cast<std::uint64_t>(r.sampleRate));
  yyjson_mut_obj_add_int(doc, root, "video_frames", r.videoFrames);
  yyjson_mut_obj_add_strcpy(doc, root, "video_encoder", r.videoEncoder.c_str());
  yyjson_mut_obj_add_bool(doc, root, "hardware_encoder", r.hardwareEncoder);
  yyjson_mut_obj_add_int(doc, root, "hardware_decoders", r.hardwareDecoders);
  yyjson_mut_val* files = yyjson_mut_arr(doc);
  for (const fs::path& f : r.files) {
    yyjson_mut_arr_add_strcpy(doc, files, platform::toUtf8(f.wstring()).c_str());
  }
  yyjson_mut_obj_add_val(doc, root, "files", files);
  std::size_t len = 0;
  char* text = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
  const bool ok = text != nullptr && platform::writeFileAtomic(file, std::string_view(text, len));
  std::free(text);
  yyjson_mut_doc_free(doc);
  return ok;
}

}  // namespace

int runExport(const ExportCliOptions& options, const fs::path& dataDir) {
  render::Preset preset{};
  if (!render::parsePreset(options.preset, &preset) || options.out.empty()) {
    log::error("--export: predefinição \"{}\" desconhecida ou falta --out", options.preset);
    return 3;
  }
  const render::PresetInfo& info = render::presetInfo(preset);
  if (preset == render::Preset::WebH264 || preset == render::Preset::WebHevc) {
    const render::EncoderSupport& enc = render::detectEncoders();
    if ((preset == render::Preset::WebH264 ? enc.h264 : enc.hevc).name.empty()) {
      log::error("--export: a máquina não tem codificador para {}", info.name);
      return 6;
    }
  }
  const bool ole = SUCCEEDED(OleInitialize(nullptr));  // plugins do projeto, se houver
  int exitCode = 0;
  {
    Session session(dataDir, nullptr, nullptr, [] { return true; }, [] {});
    std::string error;
    if (!session.open(options.project, &error)) {
      log::error("--export: o projeto não abriu: {}", error);
      exitCode = 2;
    }
    platform::GraphicsDevice gfx;
    if (exitCode == 0 && info.video) {
      if (gfx.create()) {
        session.setGraphics(&gfx, !options.softwareDecode);
      } else {
        log::error("--export: sem Direct3D 11 para o vídeo");
        exitCode = 5;
      }
    }
    render::ExportSettings s;
    s.preset = preset;
    s.output = fs::absolute(options.out);
    std::error_code ec;
    fs::create_directories(s.output.parent_path(), ec);  // a janela escolhe uma pasta que existe
    s.start = seconds(options.startSeconds);
    s.end = options.endSeconds >= 0.0 ? seconds(options.endSeconds) : session.project().endTime();
    if (options.tailSeconds >= 0.0) {
      s.tail = seconds(options.tailSeconds);
    }
    s.width = options.width;
    s.height = options.height;
    if (!options.fps.empty()) {
      static constexpr struct {
        const char* text;
        Rational rate;
      } kRates[] = {{"23.976", frame_rates::k23_976}, {"24", frame_rates::k24},
                    {"25", frame_rates::k25},         {"29.97", frame_rates::k29_97},
                    {"30", frame_rates::k30},         {"50", frame_rates::k50},
                    {"59.94", frame_rates::k59_94},   {"60", frame_rates::k60}};
      for (const auto& r : kRates) {
        if (options.fps == r.text) {
          s.frameRate = r.rate;
        }
      }
      if (s.frameRate.num == 0 && exitCode == 0) {
        log::error("--export: --fps {} não é uma taxa do projeto", options.fps);
        exitCode = 3;
      }
    }
    s.wav = options.wav == "16"    ? render::WavFormat::Pcm16
            : options.wav == "32f" ? render::WavFormat::Float32
                                   : render::WavFormat::Pcm24;
    session.setExportWorkers(options.workers);
    if (exitCode == 0 && !session.startExport(s, &error)) {
      log::error("--export: {}", error);
      exitCode = 7;
    }
    if (exitCode == 0) {
      while (session.exporting()) {
        session.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      const std::optional<render::Exporter::Result> r = session.takeExportResult();
      if (!r.has_value() || !r->ok) {
        log::error("--export: {}", r.has_value() ? r->error : "sem resultado");
        exitCode = 7;
      }
      if (r.has_value() && !options.report.empty() && !writeReport(options.report, *r, info)) {
        log::error("--export: não foi possível gravar {}",
                   platform::toUtf8(options.report.wstring()));
        exitCode = exitCode == 0 ? 4 : exitCode;
      }
    }
    session.shutdown();
    gfx.reset();
  }
  if (ole) {
    OleUninitialize();
  }
  return exitCode;
}

}  // namespace naar::ui
