// naar-gen-media: mídia de teste e projetos de benchmark (seções 12 e 15).
//
//   naar-gen-media wav <saida.wav> <tom|ruido|mistura> <segundos> <taxa> <16|24|32f>
//                  [canais=2] [freq=440]
//   naar-gen-media conjunto <pasta>
//       Tons e ruído em WAV de 44,1/48/96 kHz e 16/24/32f bits (seção 15).
//   naar-gen-media bench <pasta> [--minutos 5] [--trilhas 32]
//       pasta/vazio.naar, pasta/audio32.naar e pasta/media/pistaNN.wav (48 kHz,
//       estéreo, 16 bits). O conteúdo é determinístico: gerar de novo produz
//       os mesmos bytes.
//   naar-gen-media plugins <pasta> --vst3 <pasta dos plugins> [--trilhas 16]
//       pasta/plugins.naar (seção 12; etapa 3, D-057): as primeiras trilhas do
//       bench (pasta/media, gere antes) com 4 efeitos VST3 gratuitos cada,
//       revezando os efeitos achados na pasta (Surge XT Effects, Airwindows
//       Consolidated...). Aponta para os plugins desta máquina: fica fora do git.
//   naar-gen-media video <saida.mp4|.mov> [--fps 60] [--segundos 60]
//                  [--largura 1920] [--altura 1080] [--codec h264|mjpeg|prores]
//                  [--textura] [--sem-flash] [--sem-audio]
//       Vídeo de teste (etapa 6, D-075): fundo preto com um quadro branco e um
//       bip de 1 kHz e 10 ms a cada segundo, ou ruído em movimento (--textura,
//       só H.264). Cada quadro leva o próprio número gravado na última fileira
//       de blocos de 16x16 (h264_writer.h).
//   naar-gen-media video-bench <pasta> [--segundos 40]
//       pasta/video1080.naar e pasta/video4k.naar (etapa 6):
//       pasta/media/video1080.mp4 (1920x1080, 60 qps) ou
//       pasta/media/video4k.mp4 (3840x2160, 30 qps), H.264 com ruído em
//       movimento e um quadro-chave por segundo, sem áudio. O video4k.naar
//       tem uma trilha; o video1080.naar, três sobrepostas (cópias do
//       arquivo, video1080_2.mp4 e video1080_3.mp4), as duas de cima com
//       opacidade 0,6 (seção 12, etapa 8).
//   naar-gen-media sincronia <pasta>
//       pasta/sync_1080p60.mp4 e as variantes de 59,94, 50, 29,97, 25 e 23,976
//       quadros por segundo, mais sync_1080p25_prores.mov e
//       sync_1080p30_mjpeg.mp4 (seção 15).
//
// A espec manda gerar a mídia com o ffmpeg.exe do build; o build só tem as
// DLLs do FFmpeg (D-032), então o gerador é este programa (D-041).

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

#include "audio/media_reader.h"
#include "gen_media/media_check.h"
#include "gen_media/video_media.h"
#include "plugins/vst3/vst3_instance.h"
#include "model/project.h"
#include "model/project_file.h"
#include "platform/win/files.h"
#include "platform/win/paths.h"

namespace fs = std::filesystem;
using naar::Flicks;
using naar::kFlicksPerSecond;

namespace {

enum class Bits : std::uint8_t { Pcm16, Pcm24, Float32 };
enum class Kind : std::uint8_t { Tone, Noise, Mix };

struct WavSpec {
  int rate = 48000;
  int channels = 2;
  Bits bits = Bits::Pcm16;
  double seconds = 1.0;
  Kind kind = Kind::Tone;
  double freq = 440.0;
  double level = 0.5;      // pico do tom
  std::uint64_t seed = 1;  // ruído
  double panDrift = 0.0;   // diferença de fase entre canais (estéreo real)
};

int bytesPerSample(Bits b) {
  return b == Bits::Pcm16 ? 2 : b == Bits::Pcm24 ? 3 : 4;
}

void put16(std::vector<char>& v, std::uint16_t x) {
  v.push_back(static_cast<char>(x & 0xFF));
  v.push_back(static_cast<char>(x >> 8));
}
void put32(std::vector<char>& v, std::uint32_t x) {
  for (int i = 0; i < 4; ++i) {
    v.push_back(static_cast<char>((x >> (8 * i)) & 0xFF));
  }
}

// Gerador de ruído determinístico (xorshift64*), uniforme em [-1, 1).
struct Noise {
  std::uint64_t s;
  explicit Noise(std::uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
  double next() {
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    const std::uint64_t r = s * 0x2545F4914F6CDD1Dull;
    return static_cast<double>(r >> 11) / static_cast<double>(1ull << 53) * 2.0 - 1.0;
  }
};

bool writeWav(const fs::path& path, const WavSpec& w) {
  const auto frames = static_cast<std::uint64_t>(std::llround(w.seconds * w.rate));
  const int bps = bytesPerSample(w.bits);
  const std::uint64_t dataBytes = frames * static_cast<std::uint64_t>(w.channels * bps);
  if (dataBytes > 0xFFFFFFF0ull) {
    std::fprintf(stderr, "arquivo grande demais para WAV\n");
    return false;
  }
  std::vector<char> h;
  h.insert(h.end(), {'R', 'I', 'F', 'F'});
  put32(h, static_cast<std::uint32_t>(36 + dataBytes));
  h.insert(h.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
  put32(h, 16);
  put16(h, w.bits == Bits::Float32 ? 3 : 1);
  put16(h, static_cast<std::uint16_t>(w.channels));
  put32(h, static_cast<std::uint32_t>(w.rate));
  put32(h, static_cast<std::uint32_t>(w.rate * w.channels * bps));
  put16(h, static_cast<std::uint16_t>(w.channels * bps));
  put16(h, static_cast<std::uint16_t>(bps * 8));
  h.insert(h.end(), {'d', 'a', 't', 'a'});
  put32(h, static_cast<std::uint32_t>(dataBytes));

  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(h.data(), static_cast<std::streamsize>(h.size()));
  Noise noise(w.seed);
  std::vector<char> buf;
  constexpr std::uint64_t kChunk = 1 << 16;
  const double twoPi = 2.0 * std::numbers::pi;
  for (std::uint64_t start = 0; start < frames; start += kChunk) {
    const std::uint64_t n = std::min(kChunk, frames - start);
    buf.clear();
    buf.reserve(static_cast<std::size_t>(n * static_cast<std::uint64_t>(w.channels * bps)));
    for (std::uint64_t i = 0; i < n; ++i) {
      const double t = static_cast<double>(start + i) / w.rate;
      for (int c = 0; c < w.channels; ++c) {
        double x = 0.0;
        const double tone = w.level * std::sin(twoPi * w.freq * t + c * w.panDrift);
        switch (w.kind) {
          case Kind::Tone:
            x = tone;
            break;
          case Kind::Noise:
            x = w.level * noise.next();
            break;
          case Kind::Mix:
            x = tone + 0.05 * noise.next();
            break;
        }
        x = std::clamp(x, -1.0, 1.0);
        switch (w.bits) {
          case Bits::Pcm16: {
            const auto v = static_cast<std::int16_t>(std::lround(x * 32767.0));
            put16(buf, static_cast<std::uint16_t>(v));
            break;
          }
          case Bits::Pcm24: {
            const auto v = static_cast<std::int32_t>(std::lround(x * 8388607.0));
            buf.push_back(static_cast<char>(v & 0xFF));
            buf.push_back(static_cast<char>((v >> 8) & 0xFF));
            buf.push_back(static_cast<char>((v >> 16) & 0xFF));
            break;
          }
          case Bits::Float32: {
            const auto f = static_cast<float>(x);
            std::uint32_t u = 0;
            std::memcpy(&u, &f, 4);
            put32(buf, u);
            break;
          }
        }
      }
    }
    out.write(buf.data(), static_cast<std::streamsize>(buf.size()));
  }
  return static_cast<bool>(out);
}

bool parseBits(const std::string& s, Bits* b) {
  if (s == "16") {
    *b = Bits::Pcm16;
  } else if (s == "24") {
    *b = Bits::Pcm24;
  } else if (s == "32f") {
    *b = Bits::Float32;
  } else {
    return false;
  }
  return true;
}

bool parseKind(const std::string& s, Kind* k) {
  if (s == "tom") {
    *k = Kind::Tone;
  } else if (s == "ruido") {
    *k = Kind::Noise;
  } else if (s == "mistura") {
    *k = Kind::Mix;
  } else {
    return false;
  }
  return true;
}

int commandWav(int argc, const std::vector<std::string>& argv) {
  if (argc < 7) {
    return 2;
  }
  WavSpec w;
  if (!parseKind(argv[3], &w.kind) || !parseBits(argv[6], &w.bits)) {
    return 2;
  }
  w.seconds = std::atof(argv[4].c_str());
  w.rate = std::atoi(argv[5].c_str());
  if (argc > 7) {
    w.channels = std::max(1, std::atoi(argv[7].c_str()));
  }
  if (argc > 8) {
    w.freq = std::atof(argv[8].c_str());
  }
  return writeWav(naar::platform::fromUtf8Path(argv[2]), w) ? 0 : 1;
}

int commandSet(const fs::path& dir) {
  int failures = 0;
  for (const int rate : {44100, 48000, 96000}) {
    for (const char* bits : {"16", "24", "32f"}) {
      for (const char* kind : {"tom", "ruido"}) {
        WavSpec w;
        w.rate = rate;
        parseBits(bits, &w.bits);
        parseKind(kind, &w.kind);
        w.seconds = 10.0;
        w.freq = 1000.0;
        const std::string name =
            std::string(kind) + "-" + std::to_string(rate) + "-" + bits + ".wav";
        failures += writeWav(dir / name, w) ? 0 : 1;
      }
    }
  }
  return failures == 0 ? 0 : 1;
}

bool writeProject(const naar::model::Project& p, const fs::path& file) {
  const naar::model::SerializedProject s = naar::model::serializeProject(p, file.parent_path());
  if (!s.states.empty()) {
    return false;  // projetos de bench não têm plugins
  }
  return naar::platform::writeFileAtomic(file, s.json);
}

// Trilha de áudio com a pista inteira como um clip (bench e plugins).
bool addMediaTrack(naar::model::Project& p, const fs::path& wav, int index) {
  naar::model::Media m;
  std::string error;
  if (!naar::audio::probeMedia(naar::platform::toUtf8(fs::absolute(wav).wstring()), &m, &error)) {
    std::fprintf(stderr, "%s: %s\n", naar::platform::toUtf8(wav.wstring()).c_str(), error.c_str());
    return false;
  }
  m.id = p.newId();
  naar::model::Track t;
  t.id = p.newId();
  t.kind = naar::model::TrackKind::Audio;
  t.name = "Trilha " + std::to_string(index + 1);
  t.pan = static_cast<float>((index % 5) - 2) * 0.25f;
  t.volumeDb = -6.0f;
  naar::model::Clip c;
  c.id = p.newId();
  c.media = m.id;
  c.start = 0;
  c.length = m.duration;
  c.fadeIn.length = kFlicksPerSecond / 100;
  c.fadeOut.length = kFlicksPerSecond / 100;
  t.clips.push_back(c);
  p.media.push_back(std::move(m));
  p.tracks.push_back(std::move(t));
  return true;
}

fs::path trackWav(const fs::path& dir, int index) {
  char name[32];
  std::snprintf(name, sizeof(name), "pista%02d.wav", index + 1);
  return dir / "media" / name;
}

int commandPlugins(const fs::path& dir, const fs::path& vst3Dir, int tracks) {
  // Efeitos (não instrumentos) dos pacotes .vst3 da pasta, em ordem de nome.
  std::vector<naar::plugins::PluginDescription> effects;
  std::vector<fs::path> modules;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(vst3Dir, ec)) {
    if (e.path().extension() == ".vst3") {
      modules.push_back(e.path());
    }
  }
  std::sort(modules.begin(), modules.end());
  for (const fs::path& m : modules) {
    std::vector<naar::plugins::PluginDescription> list;
    std::string error;
    if (!naar::plugins::vst3::describeModule(naar::platform::toUtf8(m.wstring()), false, list,
                                             &error)) {
      std::fprintf(stderr, "%s: %s\n", naar::platform::toUtf8(m.wstring()).c_str(), error.c_str());
      continue;
    }
    for (naar::plugins::PluginDescription& d : list) {
      if (!d.isInstrument) {
        std::printf("efeito: %s (%s)\n", d.name.c_str(), d.vendor.c_str());
        effects.push_back(std::move(d));
      }
    }
  }
  if (effects.empty()) {
    std::fprintf(stderr, "nenhum efeito VST3 em %s\n",
                 naar::platform::toUtf8(vst3Dir.wstring()).c_str());
    return 1;
  }
  naar::model::Project p = naar::model::makeEmptyProject();
  for (int i = 0; i < tracks; ++i) {
    if (!addMediaTrack(p, trackWav(dir, i), i)) {
      std::fprintf(stderr, "rode antes: naar-gen-media bench %s\n",
                   naar::platform::toUtf8(dir.wstring()).c_str());
      return 1;
    }
    for (int k = 0; k < 4; ++k) {
      const naar::plugins::PluginDescription& d =
          effects[static_cast<std::size_t>(i * 4 + k) % effects.size()];
      naar::model::PluginSlot s;
      s.id = p.newId();
      s.pluginId = d.id;
      s.name = d.name;
      s.vendor = d.vendor;
      s.path = d.path;
      p.tracks.back().inserts.push_back(std::move(s));
    }
  }
  if (!writeProject(p, dir / "plugins.naar")) {
    std::fprintf(stderr, "não gravou plugins.naar\n");
    return 1;
  }
  std::printf("%d trilhas, %d plugins\n", tracks, tracks * 4);
  return 0;
}

int commandBench(const fs::path& dir, double minutes, int tracks) {
  using naar::model::Id;
  fs::create_directories(dir / "media");
  if (!writeProject(naar::model::makeEmptyProject(), dir / "vazio.naar")) {
    std::fprintf(stderr, "não gravou vazio.naar\n");
    return 1;
  }
  naar::model::Project p = naar::model::makeEmptyProject();
  for (int i = 0; i < tracks; ++i) {
    const fs::path wav = trackWav(dir, i);
    const std::string name = naar::platform::toUtf8(wav.filename().wstring());
    WavSpec w;
    w.rate = 48000;
    w.channels = 2;
    w.bits = Bits::Pcm16;
    w.seconds = minutes * 60.0;
    w.kind = Kind::Mix;
    w.freq = 110.0 * std::pow(2.0, i / 12.0);  // uma nota por trilha
    w.level = 0.1;
    w.seed = static_cast<std::uint64_t>(i) + 1;
    w.panDrift = 0.3;
    std::printf("%s\n", name.c_str());
    if (!writeWav(wav, w)) {
      std::fprintf(stderr, "não gravou %s\n", name.c_str());
      return 1;
    }
    if (!addMediaTrack(p, wav, i)) {
      return 1;
    }
  }
  if (!writeProject(p, dir / "audio32.naar")) {
    std::fprintf(stderr, "não gravou audio32.naar\n");
    return 1;
  }
  return 0;
}

bool parseFps(const std::string& s, int* num, int* den) {
  struct Rate {
    const char* text;
    int num;
    int den;
  };
  static constexpr Rate kRates[] = {{"23.976", 24000, 1001}, {"24", 24, 1}, {"25", 25, 1},
                                    {"29.97", 30000, 1001},  {"30", 30, 1}, {"50", 50, 1},
                                    {"59.94", 60000, 1001},  {"60", 60, 1}};
  for (const Rate& r : kRates) {
    if (s == r.text) {
      *num = r.num;
      *den = r.den;
      return true;
    }
  }
  return false;
}

int writeVideoFile(const fs::path& path, const naar::testmedia::VideoSpec& spec) {
  std::printf("%s\n", naar::platform::toUtf8(path.filename().wstring()).c_str());
  std::string error;
  if (!naar::testmedia::writeVideo(path, spec, &error)) {
    std::fprintf(stderr, "%s: %s\n", naar::platform::toUtf8(path.wstring()).c_str(), error.c_str());
    return 1;
  }
  return 0;
}

int commandVideo(const std::vector<std::string>& argv) {
  naar::testmedia::VideoSpec spec;
  for (std::size_t i = 3; i < argv.size(); ++i) {
    const std::string& a = argv[i];
    const bool hasValue = i + 1 < argv.size();
    if (a == "--textura") {
      spec.texture = true;
      spec.flash = false;
    } else if (a == "--sem-flash") {
      spec.flash = false;
    } else if (a == "--sem-audio") {
      spec.audio = false;
    } else if (a == "--fps" && hasValue) {
      if (!parseFps(argv[++i], &spec.fpsNum, &spec.fpsDen)) {
        return 2;
      }
    } else if (a == "--segundos" && hasValue) {
      spec.seconds = std::atof(argv[++i].c_str());
    } else if (a == "--largura" && hasValue) {
      spec.width = std::atoi(argv[++i].c_str());
    } else if (a == "--altura" && hasValue) {
      spec.height = std::atoi(argv[++i].c_str());
    } else if (a == "--codec" && hasValue) {
      const std::string& c = argv[++i];
      if (c == "h264") {
        spec.codec = naar::testmedia::VideoCodec::H264;
      } else if (c == "mjpeg") {
        spec.codec = naar::testmedia::VideoCodec::Mjpeg;
      } else if (c == "prores") {
        spec.codec = naar::testmedia::VideoCodec::ProRes;
      } else {
        return 2;
      }
    } else {
      return 2;
    }
  }
  if (spec.width < 16 || spec.height < 16 || spec.width % 2 != 0 || spec.height % 2 != 0 ||
      spec.seconds <= 0.0 || (spec.texture && spec.codec != naar::testmedia::VideoCodec::H264)) {
    return 2;
  }
  return writeVideoFile(naar::platform::fromUtf8Path(argv[2]), spec);
}

// Projeto com uma trilha de vídeo e o arquivo inteiro como um clip; a grade e
// o tamanho do projeto são os do vídeo.
// layers > 1 (video1080.naar da seção 12, etapa 8): uma trilha por arquivo,
// com as de cima em opacidade 0,6. Cada camada é uma cópia do arquivo, para
// ter o próprio decodificador como três vídeos diferentes.
bool writeVideoProject(const fs::path& media, const fs::path& project, int layers = 1) {
  std::vector<fs::path> files = {media};
  for (int i = 2; i <= layers; ++i) {
    fs::path copy = media;
    copy.replace_filename(
        std::format(L"{}_{}{}", media.stem().wstring(), i, media.extension().wstring()));
    std::error_code ec;
    fs::copy_file(media, copy, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      std::fprintf(stderr, "não copiou %s\n", naar::platform::toUtf8(copy.wstring()).c_str());
      return false;
    }
    files.push_back(copy);
  }
  naar::model::Project p = naar::model::makeEmptyProject();
  for (std::size_t layer = 0; layer < files.size(); ++layer) {
    naar::model::Media m;
    std::string error;
    if (!naar::audio::probeMedia(naar::platform::toUtf8(fs::absolute(files[layer]).wstring()), &m,
                                 &error)) {
      std::fprintf(stderr, "%s: %s\n", naar::platform::toUtf8(files[layer].wstring()).c_str(),
                   error.c_str());
      return false;
    }
    const naar::model::MediaStream* v = m.videoStream(0);
    if (v == nullptr) {
      return false;
    }
    p.settings.frameRate = v->frameRate;
    p.settings.width = v->width;
    p.settings.height = v->height;
    m.id = p.newId();
    naar::model::Track t;
    t.id = p.newId();
    t.kind = naar::model::TrackKind::Video;
    t.name = std::format("Vídeo {}", layer + 1);
    naar::model::Clip c;
    c.id = p.newId();
    c.kind = naar::model::ClipKind::Video;
    c.media = m.id;
    c.length = v->duration > 0 ? v->duration : m.duration;
    c.video.opacity = layer == 0 ? 1.0 : 0.6;
    if (layer > 0) {
      t.clips.push_back(c);
      p.media.push_back(std::move(m));
      p.tracks.insert(p.tracks.begin(), std::move(t));  // a última fica em cima
      continue;
    }
    // Com áudio (flash+bip): o clip de áudio vinculado, como a importação faz.
    if (m.audioStream(0) != nullptr) {
      c.linkGroup = p.newId();
      naar::model::Track a;
      a.id = p.newId();
      a.kind = naar::model::TrackKind::Audio;
      a.name = "Áudio 1";
      naar::model::Clip ac = c;
      ac.id = p.newId();
      ac.kind = naar::model::ClipKind::Audio;
      a.clips.push_back(ac);
      p.tracks.push_back(std::move(a));
    }
    t.clips.push_back(c);
    p.media.push_back(std::move(m));
    p.tracks.insert(p.tracks.begin(), std::move(t));
  }
  return writeProject(p, project);
}

// export.naar (seção 12): 2 minutos de vídeo 1080p60 (o arquivo do
// video1080 três vezes seguidas, cortes secos) e duas trilhas de áudio.
int commandExportBench(const fs::path& dir) {
  std::error_code ec;
  fs::create_directories(dir / "media", ec);
  const fs::path video = dir / "media" / "video1080.mp4";
  if (!fs::exists(video)) {
    naar::testmedia::VideoSpec spec;
    spec.seconds = 40.0;
    spec.texture = true;
    spec.flash = false;
    spec.audio = false;
    spec.gop = 60;
    if (writeVideoFile(video, spec) != 0) {
      return 1;
    }
  }
  const fs::path tone = dir / "media" / "exportacao.wav";
  WavSpec w;
  w.kind = Kind::Mix;
  w.seconds = 120.0;
  w.rate = 48000;
  w.bits = Bits::Pcm24;
  w.channels = 2;
  if (!writeWav(tone, w)) {
    return 1;
  }
  naar::model::Media m;
  std::string error;
  if (!naar::audio::probeMedia(naar::platform::toUtf8(fs::absolute(video).wstring()), &m, &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }
  const naar::model::MediaStream* v = m.videoStream(0);
  if (v == nullptr || v->duration <= 0) {
    return 1;
  }
  naar::model::Project p = naar::model::makeEmptyProject();
  p.settings.frameRate = v->frameRate;
  p.settings.width = v->width;
  p.settings.height = v->height;
  m.id = p.newId();
  naar::model::Track t;
  t.id = p.newId();
  t.kind = naar::model::TrackKind::Video;
  t.name = "Vídeo 1";
  for (int i = 0; i < 3; ++i) {
    naar::model::Clip c;
    c.id = p.newId();
    c.kind = naar::model::ClipKind::Video;
    c.media = m.id;
    c.start = i * v->duration;
    c.length = v->duration;
    t.clips.push_back(c);
  }
  p.media.push_back(std::move(m));
  p.tracks.push_back(std::move(t));
  if (!addMediaTrack(p, tone, 0) || !addMediaTrack(p, tone, 1)) {
    return 1;
  }
  return writeProject(p, dir / "export.naar") ? 0 : 1;
}

int commandAnalyze(const fs::path& file, const fs::path& prefix) {
  std::string error;
  if (!naar::testmedia::analyze(file, prefix, &error)) {
    std::fprintf(stderr, "%s: %s\n", naar::platform::toUtf8(file.wstring()).c_str(), error.c_str());
    return 1;
  }
  return 0;
}

int commandOpenMf(const fs::path& file, const fs::path& prefix) {
  naar::testmedia::PlaybackCheck c;
  std::string error;
  const bool ok = naar::testmedia::openWithMediaFoundation(file, prefix, &c, &error);
  std::string escaped;
  for (const char ch : error) {
    escaped += ch == '"' || ch == '\\' ? std::string("\\") + ch : std::string(1, ch);
  }
  std::printf(
      "{\"ok\": %s, \"error\": \"%s\", \"video_frames\": %lld, \"audio_samples\": %lld, "
      "\"sample_rate\": %d, \"width\": %d, \"height\": %d, \"duration\": %.6f}\n",
      ok ? "true" : "false", escaped.c_str(), static_cast<long long>(c.videoFrames),
      static_cast<long long>(c.audioSamples), c.sampleRate, c.width, c.height, c.durationSeconds);
  if (c.unavailable) {
    return 3;  // sem Media Foundation (Windows Server sem o recurso)
  }
  return ok ? 0 : 1;
}

int commandVideoBench(const fs::path& dir, double seconds) {
  struct Bench {
    const char* name;
    int width;
    int height;
    int fps;
    int layers;  // seção 12: o video1080 tem 3 trilhas sobrepostas, com opacidade
  };
  static constexpr Bench kBench[] = {{"video1080", 1920, 1080, 60, 3},
                                     {"video4k", 3840, 2160, 30, 1}};
  std::error_code ec;
  fs::create_directories(dir / "media", ec);
  for (const Bench& b : kBench) {
    naar::testmedia::VideoSpec spec;
    spec.width = b.width;
    spec.height = b.height;
    spec.fpsNum = b.fps;
    spec.seconds = seconds;
    spec.texture = true;
    spec.flash = false;
    spec.audio = false;
    spec.gop = b.fps;
    const fs::path media = dir / "media" / (std::string(b.name) + ".mp4");
    if (writeVideoFile(media, spec) != 0 ||
        !writeVideoProject(media, dir / (std::string(b.name) + ".naar"), b.layers)) {
      std::fprintf(stderr, "não gravou %s\n", b.name);
      return 1;
    }
  }
  return 0;
}

int commandSync(const fs::path& dir) {
  using naar::testmedia::VideoCodec;
  struct Variant {
    const char* name;
    int num;
    int den;
    VideoCodec codec;
  };
  static constexpr Variant kVariants[] = {
      {"sync_1080p60.mp4", 60, 1, VideoCodec::H264},
      {"sync_1080p5994.mp4", 60000, 1001, VideoCodec::H264},
      {"sync_1080p50.mp4", 50, 1, VideoCodec::H264},
      {"sync_1080p2997.mp4", 30000, 1001, VideoCodec::H264},
      {"sync_1080p25.mp4", 25, 1, VideoCodec::H264},
      {"sync_1080p23976.mp4", 24000, 1001, VideoCodec::H264},
      {"sync_1080p25_prores.mov", 25, 1, VideoCodec::ProRes},
      {"sync_1080p30_mjpeg.mp4", 30, 1, VideoCodec::Mjpeg},
  };
  std::error_code ec;
  fs::create_directories(dir, ec);
  int failures = 0;
  for (const Variant& v : kVariants) {
    naar::testmedia::VideoSpec spec;
    spec.fpsNum = v.num;
    spec.fpsDen = v.den;
    spec.codec = v.codec;
    failures += writeVideoFile(dir / v.name, spec);
  }
  return failures == 0 ? 0 : 1;
}

void usage() {
  std::fprintf(stderr,
               "uso:\n"
               "  naar-gen-media wav <saida.wav> <tom|ruido|mistura> <segundos> <taxa> "
               "<16|24|32f> [canais] [freq]\n"
               "  naar-gen-media conjunto <pasta>\n"
               "  naar-gen-media bench <pasta> [--minutos 5] [--trilhas 32]\n"
               "  naar-gen-media plugins <pasta> --vst3 <pasta dos plugins> [--trilhas 16]\n"
               "  naar-gen-media video <saida.mp4|.mov> [--fps 60] [--segundos 60] "
               "[--largura 1920] [--altura 1080] [--codec h264|mjpeg|prores] [--textura] "
               "[--sem-flash] [--sem-audio]\n"
               "  naar-gen-media video-bench <pasta> [--segundos 40]\n"
               "  naar-gen-media sincronia <pasta>\n"
               "  naar-gen-media projeto <midia> <saida.naar>\n"
               "  naar-gen-media exportacao <pasta>\n"
               "  naar-gen-media analisar <arquivo> <prefixo>\n"
               "  naar-gen-media abrir-mf <arquivo> [prefixo]\n");
}

}  // namespace

int wmain(int argc, wchar_t** wargv) {
  SetConsoleOutputCP(CP_UTF8);
  std::vector<std::string> argv;
  argv.reserve(static_cast<std::size_t>(argc));
  for (int i = 0; i < argc; ++i) {
    argv.push_back(naar::platform::toUtf8(wargv[i]));
  }
  if (argc < 3) {
    usage();
    return 2;
  }
  const std::string& cmd = argv[1];
  int code = 2;
  if (cmd == "wav") {
    code = commandWav(argc, argv);
  } else if (cmd == "conjunto") {
    code = commandSet(naar::platform::fromUtf8Path(argv[2]));
  } else if (cmd == "bench") {
    double minutes = 5.0;
    int tracks = 32;
    for (int i = 3; i + 1 < argc; i += 2) {
      if (argv[i] == "--minutos") {
        minutes = std::atof(argv[i + 1].c_str());
      } else if (argv[i] == "--trilhas") {
        tracks = std::atoi(argv[i + 1].c_str());
      }
    }
    code = commandBench(naar::platform::fromUtf8Path(argv[2]), minutes, tracks);
  } else if (cmd == "video") {
    code = commandVideo(argv);
  } else if (cmd == "video-bench") {
    double seconds = 40.0;
    for (int i = 3; i + 1 < argc; i += 2) {
      if (argv[i] == "--segundos") {
        seconds = std::atof(argv[i + 1].c_str());
      }
    }
    code = seconds > 0.0 ? commandVideoBench(naar::platform::fromUtf8Path(argv[2]), seconds) : 2;
  } else if (cmd == "sincronia") {
    code = commandSync(naar::platform::fromUtf8Path(argv[2]));
  } else if (cmd == "projeto" && argc >= 4) {
    code = writeVideoProject(naar::platform::fromUtf8Path(argv[2]),
                             naar::platform::fromUtf8Path(argv[3]))
               ? 0
               : 1;
  } else if (cmd == "exportacao") {
    code = commandExportBench(naar::platform::fromUtf8Path(argv[2]));
  } else if (cmd == "analisar" && argc >= 4) {
    code = commandAnalyze(naar::platform::fromUtf8Path(argv[2]),
                          naar::platform::fromUtf8Path(argv[3]));
  } else if (cmd == "abrir-mf") {
    code = commandOpenMf(naar::platform::fromUtf8Path(argv[2]),
                         argc >= 4 ? naar::platform::fromUtf8Path(argv[3]) : fs::path());
  } else if (cmd == "plugins") {
    int tracks = 16;
    std::string vst3;
    for (int i = 3; i + 1 < argc; i += 2) {
      if (argv[i] == "--vst3") {
        vst3 = argv[i + 1];
      } else if (argv[i] == "--trilhas") {
        tracks = std::atoi(argv[i + 1].c_str());
      }
    }
    if (!vst3.empty()) {
      code = commandPlugins(naar::platform::fromUtf8Path(argv[2]),
                            naar::platform::fromUtf8Path(vst3), std::max(1, tracks));
    }
  }
  if (code == 2) {
    usage();
  }
  return code;
}