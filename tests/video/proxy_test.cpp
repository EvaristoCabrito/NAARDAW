// Etapa 8: proxies (seção 7).

#include <doctest/doctest.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>

#include "audio/media_reader.h"
#include "platform/win/paths.h"
#include "render/timeline.h"
#include "ui/edit_actions.h"
#include "ui/editor_state.h"
#include "ui/session.h"
#include "video/frame_cache.h"
#include "video/frame_converter.h"
#include "video/proxy.h"
#include "video/video_decoder.h"
#include "video_support.h"

using naar::testmedia::VideoCodec;
using naar::testmedia::VideoSpec;
using Clock = std::chrono::steady_clock;

namespace {

VideoSpec hevcSpec() {
  VideoSpec s;
  s.width = 3840;
  s.height = 2160;
  s.fpsNum = 30;
  s.fpsDen = 1;
  s.seconds = 4.0;
  s.codec = VideoCodec::Hevc;
  s.gop = 60;  // GOP longo: 2 s entre quadros-chave
  return s;
}

// O 4K HEVC de teste, ou vazio sem codificador HEVC (o runner do CI: o FFmpeg
// do build não tem x265 e a máquina não tem NVENC/AMF/QSV).
std::filesystem::path hevcVideo() {
  try {
    return naartest::testVideo("proxy_4k_hevc.mov", hevcSpec());
  } catch (const std::exception& e) {
    if (std::string(e.what()).find(naar::testmedia::kNoHevcEncoder) == std::string::npos) {
      throw;
    }
    MESSAGE("sem codificador HEVC nesta máquina: o 4K HEVC não foi gerado (" << e.what() << ")");
    return {};
  }
}

// Decodifica o proxy inteiro, ampliando cada quadro ao tamanho original, e
// confere o número gravado: o quadro n do proxy é o quadro n do original.
int checkProxyFrames(const std::filesystem::path& file, const VideoSpec& spec) {
  naar::platform::GraphicsDevice& g = naartest::gpu();
  naar::video::VideoDecoder dec;
  naar::video::VideoDecoder::Options o;
  o.device = g.device();
  o.lock = g.multithread();
  o.hardware = false;
  std::string error;
  REQUIRE_MESSAGE(dec.open(naar::platform::toUtf8(file.wstring()), 0, o, &error), error);
  naar::video::FrameConverter conv;
  REQUIRE(conv.create(g.device()));
  naar::video::FrameCache cache(256ull << 20);
  int frames = 0;
  std::int64_t index = -1;
  while (dec.decodeNext(&index)) {
    CHECK(index == frames);
    auto f = cache.acquire(g.device(), naar::video::FrameKey{1, index, naar::video::Quality::Full},
                           spec.width, spec.height);
    REQUIRE(f != nullptr);
    REQUIRE(dec.render(conv, g.context(), f->rtv.Get(), spec.width, spec.height));
    const naartest::FrameCode code = naartest::readFrame(*f, spec.width, spec.height);
    REQUIRE(code.ok);
    CHECK(code.code == static_cast<std::uint32_t>(index));
    ++frames;
  }
  return frames;
}

}  // namespace

TEST_CASE("proxies: sonda pede proxy acima de 1080p e para HEVC/AV1 de GOP longo") {
  using naar::video::ProxyProbe;
  using naar::video::wantsProxy;
  CHECK(wantsProxy(ProxyProbe{3840, 2160, "h264", false}));
  CHECK(wantsProxy(ProxyProbe{2560, 1440, "prores", false}));
  CHECK(wantsProxy(ProxyProbe{1920, 1080, "hevc", true}));
  CHECK(wantsProxy(ProxyProbe{1280, 720, "av1", true}));
  CHECK_FALSE(wantsProxy(ProxyProbe{1920, 1080, "hevc", false}));  // só intra
  CHECK_FALSE(wantsProxy(ProxyProbe{1920, 1080, "h264", true}));
  CHECK_FALSE(wantsProxy(ProxyProbe{1280, 720, "mjpeg", false}));

  // H.264 de GOP longo em 1080p: a sonda vê os quadros que não são chave.
  VideoSpec h264;
  h264.seconds = 3.0;
  ProxyProbe p;
  std::string error;
  REQUIRE(naar::video::probeProxy(naartest::testVideo("curto_1080p60.mp4", h264), 0, &p, &error));
  CHECK(p.width == 1920);
  CHECK(p.height == 1080);
  CHECK(p.codec == "h264");
  CHECK(p.longGop);
  CHECK_FALSE(wantsProxy(p));
  // MJPEG: intra.
  VideoSpec mjpeg = h264;
  mjpeg.codec = VideoCodec::Mjpeg;
  mjpeg.fpsNum = 30;
  REQUIRE(naar::video::probeProxy(naartest::testVideo("curto_mjpeg.mp4", mjpeg), 0, &p, &error));
  CHECK(p.codec == "mjpeg");
  CHECK_FALSE(p.longGop);
}

TEST_CASE("proxies: MJPEG em 1/2, áudio copiado, mesmos quadros; cancelar não deixa arquivo") {
  // Fonte H.264 1080p60 com áudio: o caminho é o mesmo do 4K HEVC.
  VideoSpec spec;
  spec.seconds = 3.0;
  const auto source = naartest::testVideo("curto_1080p60.mp4", spec);
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / L"naar-proxy-teste";
  std::filesystem::remove_all(dir);
  naar::video::ProxyJob job;
  job.key = 1;
  job.source = source;
  job.output = dir / L"proxy.mov";
  std::atomic<bool> cancel{false};
  std::atomic<double> progress{0.0};
  std::string error;
  REQUIRE_MESSAGE(naar::video::makeProxy(job, cancel, &progress, &error), error);
  CHECK(progress.load() == doctest::Approx(1.0));
  CHECK_FALSE(std::filesystem::exists(dir / L"proxy.mov.part"));

  naar::model::Media m;
  REQUIRE_MESSAGE(naar::audio::probeMedia(naar::platform::toUtf8(job.output.wstring()), &m, &error),
                  error);
  const naar::model::MediaStream* v = m.videoStream(0);
  REQUIRE(v != nullptr);
  CHECK(v->index == 0);  // o player lê o vídeo do proxy no fluxo 0
  CHECK(v->width == 960);
  CHECK(v->height == 540);
  CHECK(v->frameRate == naar::Rational{60, 1});
  const naar::model::MediaStream* a = m.audioStream(0);
  REQUIRE(a != nullptr);
  CHECK(a->sampleRate == 48000);
  CHECK(a->channels == 2);
  naar::video::ProxyProbe probe;
  REQUIRE(naar::video::probeProxy(job.output, 0, &probe, &error));
  CHECK(probe.codec == "mjpeg");
  CHECK_FALSE(probe.longGop);
  CHECK(checkProxyFrames(job.output, spec) == 180);

  // Cancelado: nem o proxy nem o .part ficam.
  job.output = dir / L"cancelado.mov";
  cancel = true;
  error.clear();
  CHECK_FALSE(naar::video::makeProxy(job, cancel, &progress, &error));
  CHECK(error.empty());
  CHECK_FALSE(std::filesystem::exists(job.output));
  CHECK_FALSE(std::filesystem::exists(dir / L"cancelado.mov.part"));
  std::filesystem::remove_all(dir);
}

TEST_CASE(
    "proxies: 4K HEVC importado gera proxy em segundo plano sem travar a interface "
    "(critério 3)") {
  const std::filesystem::path source = hevcVideo();
  if (source.empty()) {
    return;
  }
  const VideoSpec spec = hevcSpec();
  naar::video::ProxyProbe probe;
  std::string error;
  REQUIRE(naar::video::probeProxy(source, 0, &probe, &error));
  CHECK(probe.codec == "hevc");
  CHECK(probe.longGop);
  CHECK(naar::video::wantsProxy(probe));

  const std::filesystem::path dir = std::filesystem::temp_directory_path() / L"naar-proxy-sessao";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  naar::ui::Session s(dir, nullptr, {}, [] { return true; }, {});
  s.setGraphics(&naartest::gpu(), naartest::hardwareDecode());
  naar::ui::EditorState e;
  const auto t0 = Clock::now();
  const auto clips = naar::ui::actions::importFiles(s, e, {source}, naar::model::kNoId, 0, &error);
  const double importMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  REQUIRE_MESSAGE(!clips.empty(), error);
  const naar::model::Id media = s.project().media.front().id;

  // A "interface": tick a cada 16 ms enquanto o proxy é feito. Nenhuma volta
  // pode demorar (o trabalho está na thread de fundo).
  double worstMs = 0.0;
  int loops = 0;
  const auto start = Clock::now();
  bool done = false;
  while (!done && Clock::now() - start < std::chrono::minutes(5)) {
    const auto a = Clock::now();
    s.tick();
    s.video().present(0, false);
    const auto st = s.proxyStatus(media);
    REQUIRE(st.has_value());
    const naar::video::ProxyMaker::Status& status =
        st.value();  // NOLINT(bugprone-unchecked-optional-access)
    REQUIRE_MESSAGE(status.state != naar::video::ProxyMaker::State::Failed, status.error);
    done = status.state == naar::video::ProxyMaker::State::Done;
    worstMs =
        std::max(worstMs, std::chrono::duration<double, std::milli>(Clock::now() - a).count());
    ++loops;
    Sleep(16);
  }
  const double totalS = std::chrono::duration<double>(Clock::now() - start).count();
  MESSAGE("importar: " << importMs << " ms; proxy em " << totalS << " s; " << loops
                       << " voltas da interface, a pior " << worstMs << " ms");
  REQUIRE(done);
  CHECK(importMs < 1000.0);
  CHECK(worstMs < 100.0);  // a interface nunca para mais que alguns quadros

  // O proxy entrou no modelo, na pasta do projeto, e o preview só o usa com o
  // botão ligado; a exportação lê o original.
  s.tick();
  const naar::model::Media& m = s.project().media.front();
  REQUIRE_FALSE(m.proxyPath.empty());
  const std::filesystem::path proxy = naar::platform::fromUtf8Path(m.proxyPath);
  CHECK(proxy.parent_path() == s.proxyFolder());
  CHECK(std::filesystem::exists(proxy));
  const auto online = [](naar::model::Id) { return true; };
  const auto preview = naar::render::videoTimeline(s.project(), online, true);
  const auto exported = naar::render::videoTimeline(s.project(), online);
  REQUIRE(preview.tracks.size() == 1);
  REQUIRE(preview.tracks[0].size() == 1);
  CHECK(preview.tracks[0][0].path == m.proxyPath);
  CHECK(preview.tracks[0][0].fileStream == 0);
  CHECK(exported.tracks[0][0].path == m.path);
  s.setUseProxies(true);
  CHECK(s.useProxies());

  naar::model::Media pm;
  REQUIRE(naar::audio::probeMedia(m.proxyPath, &pm, &error));
  REQUIRE(pm.videoStream(0) != nullptr);
  CHECK(pm.videoStream(0)->width == 1920);
  CHECK(pm.videoStream(0)->height == 1080);
  CHECK(pm.audioStream(0) != nullptr);
  CHECK(checkProxyFrames(proxy, spec) == 120);
}
