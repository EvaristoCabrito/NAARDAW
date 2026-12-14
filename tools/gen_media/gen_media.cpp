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
#include <fstream>
#include <numbers>
#include <string>
#include <vector>

#include "audio/media_reader.h"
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

void usage() {
  std::fprintf(stderr,
               "uso:\n"
               "  naar-gen-media wav <saida.wav> <tom|ruido|mistura> <segundos> <taxa> "
               "<16|24|32f> [canais] [freq]\n"
               "  naar-gen-media conjunto <pasta>\n"
               "  naar-gen-media bench <pasta> [--minutos 5] [--trilhas 32]\n"
               "  naar-gen-media plugins <pasta> --vst3 <pasta dos plugins> [--trilhas 16]\n");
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