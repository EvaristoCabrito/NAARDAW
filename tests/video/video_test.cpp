// Etapa 6: decodificação de vídeo, cache de quadros, preview e sincronia.

#include <doctest/doctest.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "audio/engine.h"
#include "platform/win/paths.h"
#include "ui/edit_actions.h"
#include "ui/editor_state.h"
#include "ui/session.h"
#include "video/frame_cache.h"
#include "video/frame_converter.h"
#include "video/video_decoder.h"
#include "video/thumbnails.h"
#include "video/video_player.h"
#include "video_support.h"

using naar::testmedia::VideoCodec;
using naar::testmedia::VideoSpec;
using naar::video::FrameCache;
using naar::video::FrameConverter;
using naar::video::FrameKey;
using naar::video::Quality;
using naar::video::VideoDecoder;

namespace {

VideoSpec shortSpec(VideoCodec codec, int fpsNum, int fpsDen) {
  VideoSpec s;
  s.seconds = 3.0;
  s.codec = codec;
  s.fpsNum = fpsNum;
  s.fpsDen = fpsDen;
  return s;
}

// Decodifica o arquivo inteiro em ordem, converte cada quadro e confere o
// número gravado nele; devolve quantos quadros saíram.
int decodeAll(const std::filesystem::path& file, const VideoSpec& spec, bool hardware,
              bool* usedHardware) {
  naar::platform::GraphicsDevice& g = naartest::gpu();
  VideoDecoder dec;
  VideoDecoder::Options o;
  o.device = g.device();
  o.lock = g.multithread();
  o.hardware = hardware;
  std::string error;
  REQUIRE_MESSAGE(dec.open(naar::platform::toUtf8(file.wstring()), 0, o, &error), error);
  FrameConverter conv;
  REQUIRE(conv.create(g.device()));
  FrameCache cache(64ull << 20);
  int frames = 0;
  std::int64_t index = -1;
  *usedHardware = false;
  while (dec.decodeNext(&index)) {
    CHECK(index == frames);
    auto f = cache.acquire(g.device(), FrameKey{1, index, Quality::Full}, spec.width, spec.height);
    REQUIRE(f != nullptr);
    REQUIRE(dec.render(conv, g.context(), f->rtv.Get(), spec.width, spec.height));
    *usedHardware = *usedHardware || dec.hardwareFrames();
    const naartest::FrameCode code = naartest::readFrame(*f, spec.width, spec.height);
    REQUIRE(code.ok);
    CHECK(code.code == static_cast<std::uint32_t>(index));
    bool flash = false;
    for (int k = 1; naar::testmedia::flashFrame(spec, k) <= index; ++k) {
      flash = flash || naar::testmedia::flashFrame(spec, k) == index;
    }
    if (flash) {
      CHECK(code.center > 240);
    } else {
      CHECK(code.center < 15);
    }
    ++frames;
  }
  return frames;
}

}  // namespace

TEST_CASE("vídeo: o H.264 do gerador decodifica quadro a quadro, por software e pela GPU") {
  const VideoSpec spec = shortSpec(VideoCodec::H264, 60, 1);
  const auto file = naartest::testVideo("curto_1080p60.mp4", spec);
  bool hw = false;
  CHECK(decodeAll(file, spec, false, &hw) == 180);
  CHECK_FALSE(hw);
  if (naartest::gpu().videoSupport() && naartest::hardwareDecode()) {
    CHECK(decodeAll(file, spec, true, &hw) == 180);
    MESSAGE("D3D11VA: " << std::string(hw ? "sim" : "não (o driver recusou o perfil)"));
  }
}

TEST_CASE("vídeo: MJPEG (faixa cheia) e ProRes 4:2:2 10 bits decodificam por software") {
  bool hw = true;
  const VideoSpec mjpeg = shortSpec(VideoCodec::Mjpeg, 30, 1);
  CHECK(decodeAll(naartest::testVideo("curto_mjpeg.mp4", mjpeg), mjpeg, true, &hw) == 90);
  CHECK_FALSE(hw);
  const VideoSpec prores = shortSpec(VideoCodec::ProRes, 25, 1);
  CHECK(decodeAll(naartest::testVideo("curto_prores.mov", prores), prores, true, &hw) == 75);
  CHECK_FALSE(hw);
}

TEST_CASE("vídeo: taxas fracionárias numeram os quadros pela taxa do fluxo") {
  const VideoSpec spec = shortSpec(VideoCodec::H264, 30000, 1001);
  bool hw = false;
  CHECK(decodeAll(naartest::testVideo("curto_2997.mp4", spec), spec, false, &hw) == 90);
}

// --- Critérios da etapa 6 ------------------------------------------------------

namespace {

using naar::Flicks;
using naar::video::VideoPlayer;
using naar::video::VideoTimeline;

// Acordado pelo player quando um quadro pedido chega.
struct Waker {
  std::mutex m;
  std::condition_variable cv;
  bool flag = false;
  std::function<void()> fn() {
    return [this] {
      {
        const std::lock_guard lock(m);
        flag = true;
      }
      cv.notify_all();
    };
  }
  void wait(std::chrono::milliseconds most) {
    std::unique_lock lock(m);
    cv.wait_for(lock, most, [this] { return flag; });
    flag = false;
  }
};

VideoTimeline oneClip(const std::filesystem::path& file, const VideoSpec& spec) {
  VideoTimeline tl;
  tl.frameRate = naar::Rational{spec.fpsNum, spec.fpsDen};
  VideoTimeline::Clip c;
  c.id = 1;
  c.source = std::hash<std::string>{}(file.string());
  c.path = naar::platform::toUtf8(file.wstring());
  c.fileStream = 0;
  c.frameRate = tl.frameRate;
  c.length = naar::secondsToFlicks(static_cast<std::int64_t>(spec.seconds));
  tl.tracks.push_back({c});
  return tl;
}

std::int64_t nowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

Flicks nsToFlicks(std::int64_t ns) {
  return static_cast<Flicks>(static_cast<double>(ns) * naar::kFlicksPerSecond / 1e9);
}

// Espera até `deadlineNs` com um temporizador de alta resolução.
class Pacer {
 public:
  Pacer()
      : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS)) {}
  ~Pacer() {
    if (timer_ != nullptr) {
      CloseHandle(timer_);
    }
  }
  Pacer(const Pacer&) = delete;
  Pacer& operator=(const Pacer&) = delete;
  void until(std::int64_t deadlineNs) {
    const std::int64_t left = deadlineNs - nowNs();
    if (left <= 0) {
      return;
    }
    if (timer_ != nullptr) {
      LARGE_INTEGER due;
      due.QuadPart = -left / 100;
      SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
      WaitForSingleObject(timer_, 1000);
    } else {
      Sleep(static_cast<DWORD>(left / 1'000'000));
    }
  }

 private:
  HANDLE timer_;
};

double processCpuSeconds() {
  FILETIME c{}, e{}, k{}, u{};
  GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
  const auto v = [](FILETIME f) {
    return static_cast<double>((static_cast<std::uint64_t>(f.dwHighDateTime) << 32) |
                               f.dwLowDateTime) *
           1e-7;
  };
  return v(k) + v(u);
}

struct PlayResult {
  std::uint64_t dropped = 0;
  std::uint64_t presented = 0;
  int wrongCodes = 0;
  int checkedCodes = 0;
  double cpuCores = 0.0;  // núcleos ocupados em média
  bool hardware = false;
};

// Toca `seconds` a partir do início com um relógio de 60 Hz, como a janela
// faz com o vsync, e confere o número gravado num quadro a cada 15.
PlayResult play(const std::filesystem::path& file, const VideoSpec& spec,
                naar::video::Quality quality, double seconds) {
  Waker waker;
  VideoPlayer player(waker.fn());
  player.setDevice(&naartest::gpu(), naartest::hardwareDecode());
  player.setQuality(quality);
  player.setTimeline(oneClip(file, spec));
  for (int i = 0; i < 500 && !player.present(0, false).exact; ++i) {
    waker.wait(std::chrono::milliseconds(10));
  }
  REQUIRE(player.present(0, false).exact);
  player.resetStats();
  Pacer pacer;
  PlayResult r;
  const std::int64_t start = nowNs();
  const double cpu0 = processCpuSeconds();
  const std::int64_t period = 1'000'000'000 / 60;
  for (std::int64_t tick = 0;; ++tick) {
    const std::int64_t at = start + tick * period;
    if (at - start > static_cast<std::int64_t>(seconds * 1e9)) {
      break;
    }
    pacer.until(at);
    const VideoPlayer::Picture pic = player.present(nsToFlicks(nowNs() - start), true);
    if (tick % 15 == 7 && pic.exact && pic.frame != nullptr) {
      const naartest::FrameCode code = naartest::readFrame(*pic.frame, spec.width, spec.height);
      ++r.checkedCodes;
      r.wrongCodes += code.ok && code.code == static_cast<std::uint32_t>(pic.sourceFrame) ? 0 : 1;
    }
  }
  const double wall = static_cast<double>(nowNs() - start) * 1e-9;
  r.cpuCores = (processCpuSeconds() - cpu0) / wall;
  const VideoPlayer::Stats st = player.stats();
  r.dropped = st.dropped;
  r.presented = st.presented;
  r.hardware = st.hardwareDecoders > 0;
  return r;
}

VideoSpec benchSpec(int width, int height, int fps, double seconds) {
  VideoSpec s;
  s.width = width;
  s.height = height;
  s.fpsNum = fps;
  s.seconds = seconds;
  s.texture = true;
  s.flash = false;
  s.audio = false;
  s.gop = fps;  // um quadro-chave por segundo, como os arquivos da medição
  return s;
}

}  // namespace

TEST_CASE("vídeo: busca em qualquer ponto mostra o quadro exato em menos de 150 ms (critério 3)") {
  const VideoSpec spec = benchSpec(1920, 1080, 60, 20.0);
  const auto file = naartest::testVideo("busca_1080p60_textura.mp4", spec);
  Waker waker;
  VideoPlayer player(waker.fn());
  player.setDevice(&naartest::gpu(), naartest::hardwareDecode());
  player.setTimeline(oneClip(file, spec));
  // Abre o decodificador (a primeira busca paga a abertura do arquivo).
  for (int i = 0; i < 500 && !player.present(0, false).exact; ++i) {
    waker.wait(std::chrono::milliseconds(10));
  }
  std::uint32_t seed = 12345;
  double worst = 0.0;
  double total = 0.0;
  constexpr int kSeeks = 40;
  for (int i = 0; i < kSeeks; ++i) {
    seed = seed * 1664525u + 1013904223u;
    const std::int64_t frame = static_cast<std::int64_t>(seed % (19u * 60u));
    const Flicks t = naar::framesToFlicks(frame, naar::Rational{60, 1});
    const auto t0 = std::chrono::steady_clock::now();
    VideoPlayer::Picture pic = player.present(t, false);
    while (!pic.exact && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3)) {
      waker.wait(std::chrono::milliseconds(2));
      pic = player.present(t, false);
    }
    const double ms =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(pic.exact);
    const naartest::FrameCode code = naartest::readFrame(*pic.frame, spec.width, spec.height);
    CHECK(code.code == static_cast<std::uint32_t>(frame));
    worst = std::max(worst, ms);
    total += ms;
  }
  const bool hardware = player.stats().hardwareDecoders > 0;
  MESSAGE("busca 1080p: média " << total / kSeeks << " ms, pior " << worst << " ms ("
                                << std::string(hardware ? "D3D11VA" : "software") << ")");
  if (hardware) {
    CHECK(worst < 150.0);
  } else {
    // Sem decodificação pela GPU (CI, WARP): o critério não se aplica (D-080).
    CHECK(worst < 3000.0);
  }
}

TEST_CASE("vídeo: 1080p60 toca sem quadros perdidos e com pouca CPU (critérios 1 e 4)") {
  const VideoSpec spec = benchSpec(1920, 1080, 60, 12.0);
  const auto file = naartest::testVideo("toca_1080p60_textura.mp4", spec);
  const PlayResult r = play(file, spec, naar::video::Quality::Full, 10.0);
  // Normalizado para a máquina de 6 núcleos do critério 4.
  const double cpu6 = r.cpuCores / 6.0 * 100.0;
  MESSAGE("1080p60: " << r.presented << " quadros, " << r.dropped << " perdidos, CPU " << cpu6
                      << "% de 6 núcleos (" << std::string(r.hardware ? "D3D11VA" : "software")
                      << ")");
  CHECK(r.wrongCodes == 0);
  CHECK(r.presented > 500);
  if (r.hardware) {
    CHECK(r.checkedCodes > 30);
    CHECK(r.dropped == 0);
    CHECK(cpu6 < 10.0);
  } else {
    // Por software o runner do CI não acompanha 60 qps: a imagem anda aos
    // saltos (D-080), mas anda.
    CHECK(r.checkedCodes > 0);
  }
}

TEST_CASE("vídeo: 4K a 1/2 de qualidade toca sem quadros perdidos (critério 1)") {
  const VideoSpec spec = benchSpec(3840, 2160, 30, 8.0);
  const auto file = naartest::testVideo("toca_2160p30_textura.mp4", spec);
  const PlayResult r = play(file, spec, naar::video::Quality::Half, 7.0);
  MESSAGE("2160p30 a 1/2: " << r.presented << " quadros, " << r.dropped << " perdidos ("
                            << std::string(r.hardware ? "D3D11VA" : "software") << ")");
  CHECK(r.wrongCodes == 0);
  CHECK(r.presented > 150);
  if (r.hardware) {
    CHECK(r.dropped == 0);
  }
}

TEST_CASE("vídeo: decodificando mais devagar que o vídeo, a imagem continua andando") {
  // O relógio corre 3 vezes o que o decodificador por software desta máquina
  // faz (medido antes): ele não acompanha, como num PC fraco a 1x.
  const VideoSpec spec = benchSpec(1920, 1080, 60, 20.0);
  const auto file = naartest::testVideo("busca_1080p60_textura.mp4", spec);
  double decodeFps = 0.0;
  {
    naar::platform::GraphicsDevice& g = naartest::gpu();
    VideoDecoder dec;
    VideoDecoder::Options o;
    o.device = g.device();
    o.lock = g.multithread();
    o.hardware = false;
    std::string error;
    REQUIRE_MESSAGE(dec.open(naar::platform::toUtf8(file.wstring()), 0, o, &error), error);
    FrameConverter conv;
    REQUIRE(conv.create(g.device()));
    FrameCache cache(256ull << 20);
    constexpr int kMeasure = 120;
    const std::int64_t t0 = nowNs();
    std::int64_t index = -1;
    for (int i = 0; i < kMeasure && dec.decodeNext(&index); ++i) {
      auto fr =
          cache.acquire(g.device(), FrameKey{2, index, Quality::Full}, spec.width, spec.height);
      REQUIRE(fr != nullptr);
      REQUIRE(dec.render(conv, g.context(), fr->rtv.Get(), spec.width, spec.height));
      cache.insert(std::move(fr));
    }
    decodeFps = kMeasure * 1e9 / static_cast<double>(nowNs() - t0);
  }
  const double speed = std::max(3.0 * decodeFps / 60.0, 2.0);
  Waker waker;
  VideoPlayer player(waker.fn());
  player.setDevice(&naartest::gpu(), false);
  player.setTimeline(oneClip(file, spec));
  for (int i = 0; i < 500 && !player.present(0, false).exact; ++i) {
    waker.wait(std::chrono::milliseconds(10));
  }
  REQUIRE(player.present(0, false).exact);
  Pacer pacer;
  std::set<std::int64_t> shown;
  int wrong = 0;
  const std::int64_t start = nowNs();
  const auto length = static_cast<std::int64_t>(std::min((spec.seconds - 1.0) / speed, 8.0) * 1e9);
  while (nowNs() - start < length) {
    const std::int64_t now = nowNs();
    const VideoPlayer::Picture pic = player.present(
        nsToFlicks(static_cast<std::int64_t>(static_cast<double>(now - start) * speed)), true);
    // Os 8 primeiros vieram da leitura antecipada de antes de tocar. Ler um
    // quadro da GPU leva milissegundos: confere o número de um a cada 8.
    if (pic.exact && pic.frame != nullptr && pic.sourceFrame >= VideoPlayer::kReadAhead &&
        shown.insert(pic.sourceFrame).second && shown.size() % 8 == 1) {
      const naartest::FrameCode code = naartest::readFrame(*pic.frame, spec.width, spec.height);
      wrong += code.ok && code.code == static_cast<std::uint32_t>(pic.sourceFrame) ? 0 : 1;
    }
    pacer.until(now + 1'000'000);
  }
  const VideoPlayer::Stats st = player.stats();
  MESSAGE("decodificador a " << decodeFps << " qps, relógio a " << speed << "x: " << shown.size()
                             << " quadros exatos mostrados, " << st.dropped << " de "
                             << st.presented << " perdidos");
  // Sem pular para a frente, o decodificador persegue o relógio sem nunca
  // alcançá-lo e a imagem para no último quadro pronto.
  CHECK(shown.size() >= 3);
  CHECK(wrong == 0);
}

TEST_CASE("vídeo: imagem e som no máximo 1 quadro fora, pela sessão (critério 2)") {
  struct Case {
    const char* name;
    int num;
    int den;
    VideoCodec codec;
  };
  const Case cases[] = {{"sinc_1080p60.mp4", 60, 1, VideoCodec::H264},
                        {"sinc_1080p2997.mp4", 30000, 1001, VideoCodec::H264},
                        {"sinc_1080p23976.mp4", 24000, 1001, VideoCodec::H264},
                        {"sinc_1080p25_prores.mov", 25, 1, VideoCodec::ProRes}};
  constexpr std::uint32_t kBlock = 480;  // 10 ms
  constexpr double kRate = 48000.0;
  constexpr std::int64_t kLatency = 960;  // a saída informada pelo "dispositivo": 20 ms
  for (const Case& cs : cases) {
    const std::string caseName = cs.name;
    CAPTURE(caseName);
    VideoSpec spec = shortSpec(cs.codec, cs.num, cs.den);
    spec.seconds = 6.0;
    spec.gop = 0;
    const auto file = naartest::testVideo(cs.name, spec);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / L"naar-video-sessao";
    std::filesystem::create_directories(dir);
    naar::ui::Session s(dir, nullptr, {}, [] { return true; }, {});
    s.prepareAudio(kRate, kBlock, 0);
    s.setGraphics(&naartest::gpu(), naartest::hardwareDecode());
    naar::ui::EditorState e;
    std::string errors;
    const auto clips = naar::ui::actions::importFiles(s, e, {file}, naar::model::kNoId, 0, &errors);
    REQUIRE_MESSAGE(clips.size() == 2, errors);
    // O primeiro vídeo definiu a grade do projeto.
    CHECK(s.project().settings.frameRate == naar::Rational{cs.num, cs.den});
    s.engine().setOutputLatency(kLatency);
    s.tick();
    REQUIRE(s.hasVideo());
    // Parado, a interface já mostra o quadro do cursor (e lê os seguintes).
    for (int i = 0; i < 500 && !s.video().present(0, false).exact; ++i) {
      Sleep(2);
    }

    // O "dispositivo": um callback a cada 10 ms com o instante do início; a
    // amostra i do bloco sai no alto-falante em início + (i + latência)/taxa.
    std::atomic<bool> quit{false};
    std::vector<float> heard;
    std::vector<std::int64_t> blockStart;
    std::thread device([&] {
      std::vector<float> left(kBlock);
      std::vector<float> right(kBlock);
      float* out[2] = {left.data(), right.data()};
      Pacer pacer;
      const std::int64_t t0 = nowNs();
      for (std::int64_t k = 0; !quit.load(); ++k) {
        pacer.until(t0 + k * 10'000'000);
        const std::int64_t now = naar::audio::midiClockNow();
        s.engine().processAt(naar::platform::AudioInputBlock{}, out, 2, kBlock, now);
        heard.insert(heard.end(), left.begin(), left.end());
        blockStart.push_back(now);
      }
    });
    s.play();
    // A interface: o quadro do instante audível, bem mais vezes que 60 Hz
    // para saber quando cada quadro entrou.
    struct Shown {
      std::int64_t at;
      std::int64_t frame;
      int center;
    };
    std::vector<Shown> shown;
    std::int64_t lastFrame = -1;
    Pacer pacer;  // Sleep(1) dorme até 15,6 ms: erro de medida maior que o medido
    const std::int64_t t0 = nowNs();
    std::int64_t lastTick = 0;
    while (nowNs() - t0 < static_cast<std::int64_t>((spec.seconds - 0.5) * 1e9)) {
      const std::int64_t now = naar::audio::midiClockNow();
      if (now - lastTick > 5'000'000) {
        s.tick();
        lastTick = now;
      }
      const auto pic = s.video().present(s.audibleTime(now), s.videoRolling());
      if (pic.exact && pic.frame != nullptr && pic.sourceFrame != lastFrame) {
        lastFrame = pic.sourceFrame;
        const naartest::FrameCode code = naartest::readFrame(*pic.frame, spec.width, spec.height);
        CHECK(code.code == static_cast<std::uint32_t>(pic.sourceFrame));
        shown.push_back({now, pic.sourceFrame, code.center});
      }
      pacer.until(now + 1'000'000);
    }
    quit = true;
    device.join();
    s.stop();
    const naar::video::VideoPlayer::Stats st = s.video().stats();

    // Bips: o primeiro valor alto depois de meio segundo de silêncio.
    std::vector<std::int64_t> beeps;
    std::size_t quiet = 0;
    for (std::size_t i = 0; i < heard.size(); ++i) {
      if (std::fabs(heard[i]) > 0.05f) {
        if (quiet > static_cast<std::size_t>(kRate / 2)) {
          const std::size_t block = i / kBlock;
          beeps.push_back(blockStart[block] +
                          static_cast<std::int64_t>((static_cast<double>(i % kBlock) + kLatency) *
                                                    1e9 / kRate));
        }
        quiet = 0;
      } else {
        ++quiet;
      }
    }
    const double frameNs = 1e9 * cs.den / cs.num;
    // Por software, com o player sem acompanhar o vídeo (runner do CI), um
    // flash pode ficar pronto no meio do próprio intervalo: entra na tela até
    // 1 quadro depois do bip, mais o tremor do relógio do runner. Esse atraso é
    // do decodificador (os quadros perdidos), não da sincronia: a sincronia é
    // medida nos flashes que entraram logo depois do quadro anterior (D-091).
    const bool lagging = st.hardwareDecoders == 0 && st.dropped * 10 > st.presented;
    int pairs = 0;
    int lateFlashes = 0;
    double worst = 0.0;
    for (int k = 1; k <= static_cast<int>(beeps.size()); ++k) {
      const std::int64_t flash = naar::testmedia::flashFrame(spec, k);
      const auto it = std::find_if(shown.begin(), shown.end(),
                                   [&](const Shown& x) { return x.frame == flash; });
      if (it == shown.end()) {
        continue;
      }
      CHECK(it->center > 200);  // é mesmo o quadro branco
      if (lagging && (it == shown.begin() || std::prev(it)->frame != flash - 1)) {
        ++lateFlashes;
        continue;
      }
      const double diff = static_cast<double>(it->at - beeps[static_cast<std::size_t>(k - 1)]);
      worst = std::max(worst, std::fabs(diff));
      CHECK(std::fabs(diff) <= frameNs);
      ++pairs;
    }
    MESSAGE(caseName << ": " << pairs << " pares flash/bip, pior diferença " << worst / 1e6
                     << " ms (1 quadro = " << frameNs / 1e6 << " ms), " << st.dropped << " de "
                     << st.presented << " quadros perdidos, " << lateFlashes
                     << " flashes atrasados pelo decodificador");
    // Cada flash mostrado tem de estar a 1 quadro do bip. Por software, se o
    // player não acompanha o vídeo (runner do CI), pode nem mostrar os flashes.
    if (st.hardwareDecoders > 0 || st.dropped * 10 <= st.presented) {
      CHECK(pairs >= 3);
    }
  }
}
TEST_CASE("vídeo: scrub de áudio opcional toca um trecho curto e para sozinho") {
  VideoSpec spec = shortSpec(VideoCodec::H264, 30, 1);
  spec.seconds = 4.0;
  const auto file = naartest::testVideo("scrub_1080p30.mp4", spec);
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / L"naar-video-scrub";
  std::filesystem::create_directories(dir);
  constexpr std::uint32_t kBlock = 480;
  naar::ui::Session s(dir, nullptr, {}, [] { return true; }, {});
  s.prepareAudio(48000.0, kBlock, 0);
  naar::ui::EditorState e;
  std::string errors;
  REQUIRE(naar::ui::actions::importFiles(s, e, {file}, naar::model::kNoId, 0, &errors).size() == 2);
  s.tick();
  std::vector<float> left(kBlock);
  std::vector<float> right(kBlock);
  float* out[2] = {left.data(), right.data()};
  // Toca `ms` de callbacks no ritmo real; devolve o pico.
  const auto pump = [&](int ms) {
    float peak = 0.0f;
    for (int t = 0; t < ms; t += 10) {
      s.engine().process(naar::platform::AudioInputBlock{}, out, 2, kBlock);
      for (const float v : left) {
        peak = std::max(peak, std::fabs(v));
      }
      s.tick();
      Sleep(10);
    }
    return peak;
  };
  // O bip de 10 ms do segundo 1 começa em 1 s: o trecho a partir de 0,98 s o pega.
  const Flicks at = naar::kFlicksPerSecond * 98 / 100;
  CHECK_FALSE(s.audioScrub());  // desligado por padrão
  s.locate(at);
  s.scrub(at);
  CHECK_FALSE(s.scrubbing());
  CHECK(pump(150) == 0.0f);

  s.setAudioScrub(true);
  float peak = 0.0f;
  for (int attempt = 0; attempt < 10 && peak < 0.05f; ++attempt) {
    s.scrub(at);  // segurando o mouse parado: o trecho se repete
    CHECK(s.scrubbing());
    peak = std::max(peak, pump(naar::ui::Session::kScrubMs + 60));
    CHECK_FALSE(s.scrubbing());
  }
  CHECK(peak > 0.05f);
  CHECK_FALSE(s.playing());
  CHECK(s.position() == at);  // o cursor fica onde o mouse está
  CHECK(pump(100) == 0.0f);   // parado depois do trecho
}
TEST_CASE("vídeo: miniaturas JPEG de 160 px por quadro-chave, guardadas no disco") {
  const VideoSpec spec = benchSpec(1920, 1080, 60, 20.0);
  const auto file = naartest::testVideo("busca_1080p60_textura.mp4", spec);
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / L"naar-video-miniaturas";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  naar::video::ThumbnailCache::Source src;
  src.path = naar::platform::toUtf8(file.wstring());
  src.stream = 0;
  src.quickHash = 0x0123456789abcdefull;
  src.frameRate = naar::Rational{60, 1};
  const Flicks at = naar::kFlicksPerSecond * 25 / 10;  // 2,5 s: quadro-chave dos 2 s
  const auto waitFor = [&](naar::video::ThumbnailCache& cache, Waker& waker) {
    naar::video::ThumbnailCache::Image img;
    for (int i = 0; i < 300 && img.srv == nullptr; ++i) {
      img = cache.get(src, at);
      if (img.srv == nullptr) {
        waker.wait(std::chrono::milliseconds(20));
      }
    }
    return img;
  };
  {
    Waker waker;
    naar::video::ThumbnailCache cache(dir, waker.fn());
    cache.setDevice(naartest::gpu().device());
    const auto img = waitFor(cache, waker);
    REQUIRE(img.srv != nullptr);
    CHECK(img.width == naar::video::ThumbnailCache::kWidth);
    CHECK(img.height == 90);
    CHECK(cache.generated() == 1);
    // Outro instante do mesmo GOP: a mesma miniatura, sem gerar outra.
    CHECK(cache.get(src, naar::kFlicksPerSecond * 29 / 10).srv == img.srv);
    CHECK(cache.generated() == 1);
    CHECK(std::filesystem::exists(dir / "0123456789abcdef_0_120.jpg"));
  }
  {
    // Próxima abertura: vem do disco.
    Waker waker;
    naar::video::ThumbnailCache cache(dir, waker.fn());
    cache.setDevice(naartest::gpu().device());
    REQUIRE(waitFor(cache, waker).srv != nullptr);
    CHECK(cache.loadedFromDisk() == 1);
    CHECK(cache.generated() == 0);
  }
  // O JPEG guarda a imagem com perda pequena.
  std::vector<std::uint8_t> rgba(std::size_t{160} * 90 * 4);
  for (int y = 0; y < 90; ++y) {
    for (int x = 0; x < 160; ++x) {
      std::uint8_t* p =
          &rgba[(static_cast<std::size_t>(y) * 160 + static_cast<std::size_t>(x)) * 4];
      p[0] = static_cast<std::uint8_t>(x * 255 / 159);
      p[1] = static_cast<std::uint8_t>(y * 255 / 89);
      p[2] = 128;
      p[3] = 255;
    }
  }
  const auto jpg = dir / "gradiente.jpg";
  REQUIRE(naar::video::ThumbnailCache::writeJpeg(jpg, rgba, 160, 90));
  std::vector<std::uint8_t> back;
  int w = 0;
  int h = 0;
  REQUIRE(naar::video::ThumbnailCache::readJpeg(jpg, &back, &w, &h));
  REQUIRE(w == 160);
  REQUIRE(h == 90);
  double err = 0.0;
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    for (int c = 0; c < 3; ++c) {
      err += std::abs(static_cast<int>(rgba[i + c]) - static_cast<int>(back[i + c]));
    }
  }
  CHECK(err / (160.0 * 90.0 * 3.0) < 4.0);
}