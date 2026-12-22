// Testes do módulo core: tempo em flicks, filas, log, verificador da thread
// de áudio.

#include <doctest/doctest.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "core/cpu_relax.h"
#include "core/log.h"
#include "core/mpsc_queue.h"
#include "core/mutex.h"
#include "core/rt_check.h"
#include "core/spsc_queue.h"
#include "core/time.h"

using namespace naar;

namespace {

constexpr std::int64_t kSampleRates[] = {44100, 48000, 88200, 96000, 192000};
constexpr Rational kFrameRates[] = {frame_rates::k23_976, frame_rates::k24, frame_rates::k25,
                                    frame_rates::k29_97,  frame_rates::k30, frame_rates::k50,
                                    frame_rates::k59_94,  frame_rates::k60};

std::string rateName(Rational r) {
  return std::to_string(r.num) + "/" + std::to_string(r.den);
}

}  // namespace

// ---------------------------------------------------------------------------
// core/time
// ---------------------------------------------------------------------------

namespace {

// As contas de 128 bits do compilador, para conferir as portáveis.
detail::U128 referenceMul(std::uint64_t a, std::uint64_t b) {
#if defined(_MSC_VER) && !defined(__clang__)
  detail::U128 r;
  r.lo = _umul128(a, b, &r.hi);
  return r;
#else
  const unsigned __int128 p = static_cast<unsigned __int128>(a) * b;
  return {static_cast<std::uint64_t>(p >> 64), static_cast<std::uint64_t>(p)};
#endif
}

std::uint64_t referenceDiv(detail::U128 n, std::uint64_t d, std::uint64_t& remainder) {
#if defined(_MSC_VER) && !defined(__clang__)
  return _udiv128(n.hi, n.lo, d, &remainder);
#else
  const unsigned __int128 v = (static_cast<unsigned __int128>(n.hi) << 64) | n.lo;
  remainder = static_cast<std::uint64_t>(v % d);
  return static_cast<std::uint64_t>(v / d);
#endif
}

}  // namespace

TEST_CASE("time (etapa 9): as contas de 128 bits sem intrínsecos, do x86, batem com as do x64") {
  // Gerador fixo: sempre os mesmos números, nos extremos e no meio.
  std::uint64_t state = 0x9E3779B97F4A7C15ull;
  const auto next = [&] {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
  };
  const std::uint64_t edges[] = {0,
                                 1,
                                 2,
                                 0xFFFFFFFFull,
                                 0x100000000ull,
                                 0x7FFFFFFFFFFFFFFFull,
                                 0xFFFFFFFFFFFFFFFFull,
                                 705600000ull,
                                 48000ull};
  std::vector<std::uint64_t> values(std::begin(edges), std::end(edges));
  for (int i = 0; i < 200; ++i) {
    values.push_back(next() >> (i % 64));
  }
  for (const std::uint64_t a : values) {
    for (const std::uint64_t b : values) {
      const detail::U128 p = detail::mul64Portable(a, b);
      const detail::U128 expected = referenceMul(a, b);
      REQUIRE(p.hi == expected.hi);
      REQUIRE(p.lo == expected.lo);
      // O produto dividido por b e por hi + 1: os dois são maiores que a
      // parte alta, como o mulDiv garante.
      for (const std::uint64_t d : {b, p.hi + 1}) {
        if (d == 0 || d <= p.hi) {
          continue;
        }
        std::uint64_t r1 = 0;
        std::uint64_t r2 = 0;
        const std::uint64_t q1 = referenceDiv(p, d, r1);
        const std::uint64_t q2 = detail::div128Portable(p, d, r2);
        REQUIRE(q2 == q1);
        REQUIRE(r2 == r1);
      }
    }
  }
}

TEST_CASE("time: mulDiv arredonda como definido em core/time.h") {
  CHECK(mulDiv(7, 1, 2, Rounding::Down) == 3);
  CHECK(mulDiv(7, 1, 2, Rounding::Nearest) == 4);
  CHECK(mulDiv(7, 1, 2, Rounding::Up) == 4);
  CHECK(mulDiv(-7, 1, 2, Rounding::Down) == -4);
  CHECK(mulDiv(-7, 1, 2, Rounding::Nearest) == -3);  // meio vai para +infinito
  CHECK(mulDiv(-7, 1, 2, Rounding::Up) == -3);
  CHECK(mulDiv(5, 1, 3, Rounding::Nearest) == 2);
  CHECK(mulDiv(4, 1, 3, Rounding::Nearest) == 1);
  CHECK(mulDiv(-5, 1, 3, Rounding::Nearest) == -2);
  CHECK(mulDiv(-4, 1, 3, Rounding::Nearest) == -1);
  CHECK(mulDiv(-6, 1, 3, Rounding::Down) == -2);
  CHECK(mulDiv(0, 123, 7, Rounding::Up) == 0);
}

TEST_CASE("time: mulDiv usa 128 bits e satura fora de int64") {
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
  constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
  // 24 h a 192 kHz em flicks vezes a taxa passa de 2^63 no meio da conta.
  const std::int64_t day = secondsToFlicks(86400);
  CHECK(flicksToSamples(day, 192000) == 86400LL * 192000);
  CHECK(flicksToSamples(-day, 192000) == -86400LL * 192000);
  CHECK(mulDiv(kMax, 2, 1, Rounding::Down) == kMax);
  CHECK(mulDiv(kMax, -2, 1, Rounding::Down) == kMin);
  CHECK(mulDiv(kMin, 1, 1, Rounding::Down) == kMin);
  CHECK(mulDiv(kMin, -1, 1, Rounding::Down) == kMax);
  CHECK(mulDiv(kMax, kMax, kMax, Rounding::Down) == kMax);
  CHECK(mulDiv(kMin, kMax, kMax, Rounding::Down) == kMin);
}

TEST_CASE("time: todas as taxas de amostragem da seção 4 são exatas") {
  for (const std::int64_t rate : kSampleRates) {
    CAPTURE(rate);
    REQUIRE(isExactSampleRate(rate));
    const std::int64_t flicksPerSample = kFlicksPerSecond / rate;
    // Duas segundos completos, amostra por amostra, mais pontos extremos.
    for (std::int64_t n = -rate; n <= rate * 2; ++n) {
      const Flicks f = samplesToFlicks(n, rate);
      if (f != n * flicksPerSample || flicksToSamples(f, rate) != n) {
        FAIL("conversão inexata em ", n);
      }
    }
    for (const std::int64_t n :
         {std::int64_t{0}, rate * 3600, rate * 86400 * 7, -rate * 86400 * 7}) {
      const Flicks f = samplesToFlicks(n, rate);
      CHECK(samplesToFlicks(n, rate, Rounding::Down) == samplesToFlicks(n, rate, Rounding::Up));
      CHECK(flicksToSamples(f, rate, Rounding::Down) == n);
      CHECK(flicksToSamples(f, rate, Rounding::Up) == n);
    }
    // Um segundo em amostras é exatamente kFlicksPerSecond.
    CHECK(samplesToFlicks(rate, rate) == kFlicksPerSecond);
  }
}

TEST_CASE("time: todas as taxas de quadro da seção 4 são exatas") {
  for (const Rational fps : kFrameRates) {
    CAPTURE(rateName(fps));
    REQUIRE(isExactFrameRate(fps));
    const Flicks flicksPerFrame = kFlicksPerSecond * fps.den / fps.num;
    REQUIRE(flicksPerFrame * fps.num == kFlicksPerSecond * fps.den);
    // Uma hora de quadros, quadro por quadro.
    const std::int64_t frames = fps.num * 3600 / fps.den + 1;
    for (std::int64_t n = -1000; n <= frames; ++n) {
      const Flicks f = framesToFlicks(n, fps);
      if (f != n * flicksPerFrame || flicksToFrames(f, fps) != n ||
          flicksToFrames(f + flicksPerFrame - 1, fps) != n || flicksToFrames(f - 1, fps) != n - 1) {
        FAIL("conversão inexata no quadro ", n);
      }
    }
  }
}

TEST_CASE("time: amostras por quadro não acumulam erro em nenhuma combinação") {
  for (const Rational fps : kFrameRates) {
    for (const std::int64_t rate : kSampleRates) {
      CAPTURE(rateName(fps));
      CAPTURE(rate);
      // Faixa [N, N+1) de cada quadro convertida para amostras (seção 9).
      const std::int64_t frames = fps.num * 3600 / fps.den;  // 1 hora
      const std::int64_t floorPerFrame = rate * fps.den / fps.num;
      std::int64_t total = 0;
      std::int64_t start = flicksToSamples(framesToFlicks(0, fps), rate);
      bool ok = true;
      for (std::int64_t n = 0; n < frames; ++n) {
        const std::int64_t end = flicksToSamples(framesToFlicks(n + 1, fps), rate);
        const std::int64_t count = end - start;
        ok = ok && (count == floorPerFrame || count == floorPerFrame + 1);
        total += count;
        start = end;
      }
      CHECK(ok);
      // Soma dos quadros = conversão direta do fim: deriva zero.
      CHECK(total == flicksToSamples(framesToFlicks(frames, fps), rate));
      CHECK(total == mulDiv(frames, rate * fps.den, fps.num, Rounding::Down));
    }
  }
}

TEST_CASE("time: taxa fora da lista usa o arredondamento padrão") {
  CHECK_FALSE(isExactSampleRate(384001));
  CHECK_FALSE(isExactFrameRate(Rational{30, 0}));
  CHECK_FALSE(isExactFrameRate(Rational{1000003, 1}));  // 705600000 não é múltiplo
  // 705600000 / 384001 = 1837,49... flicks por amostra.
  CHECK(samplesToFlicks(1, 384001) == 1837);
  CHECK(samplesToFlicks(2, 384001, Rounding::Down) == 3674);
  CHECK(samplesToFlicks(2, 384001, Rounding::Up) == 3675);
}

// ---------------------------------------------------------------------------
// core/spsc_queue e core/mpsc_queue
// ---------------------------------------------------------------------------

TEST_CASE("spsc: cheia e vazia") {
  SpscQueue<int, 4> q;
  int v = 0;
  CHECK_FALSE(q.tryPop(v));
  CHECK(q.tryPush(1));
  CHECK(q.tryPush(2));
  CHECK(q.tryPush(3));
  CHECK(q.tryPush(4));
  CHECK_FALSE(q.tryPush(5));
  CHECK(q.sizeApprox() == 4);
  CHECK(q.tryPop(v));
  CHECK(v == 1);
  CHECK(q.tryPush(5));
  for (int expected = 2; expected <= 5; ++expected) {
    CHECK(q.tryPop(v));
    CHECK(v == expected);
  }
  CHECK_FALSE(q.tryPop(v));
}

TEST_CASE("spsc: estresse com 100 milhões de itens entre duas threads, sem perda") {
  constexpr std::uint64_t kItems = 100'000'000;
  auto q = std::make_unique<SpscQueue<std::uint64_t, 4096>>();

  std::thread producer([&] {
    for (std::uint64_t i = 0; i < kItems; ++i) {
      while (!q->tryPush(i)) {
        cpuRelax();
      }
    }
  });

  std::uint64_t expected = 0;
  std::uint64_t outOfOrder = 0;
  std::uint64_t sum = 0;
  while (expected < kItems) {
    std::uint64_t v = 0;
    if (q->tryPop(v)) {
      outOfOrder += (v != expected) ? 1 : 0;
      sum += v;
      ++expected;
    } else {
      cpuRelax();
    }
  }
  producer.join();

  std::uint64_t extra = 0;
  CHECK_FALSE(q->tryPop(extra));
  CHECK(expected == kItems);
  CHECK(outOfOrder == 0);
  CHECK(sum == kItems * (kItems - 1) / 2);
}

TEST_CASE("mpsc: 4 produtores, nenhum item perdido nem duplicado") {
  constexpr int kProducers = 4;
  constexpr std::uint64_t kPerProducer = 1'000'000;
  auto q = std::make_unique<MpscQueue<std::uint64_t, 1024>>();
  std::vector<std::thread> producers;
  producers.reserve(kProducers);
  for (int p = 0; p < kProducers; ++p) {
    producers.emplace_back([&, p] {
      for (std::uint64_t i = 0; i < kPerProducer; ++i) {
        const std::uint64_t value = (static_cast<std::uint64_t>(p) << 32) | i;
        while (!q->tryPush(value)) {
          cpuRelax();
        }
      }
    });
  }
  std::vector<std::uint64_t> next(kProducers, 0);
  std::uint64_t received = 0;
  bool ordered = true;
  while (received < kProducers * kPerProducer) {
    std::uint64_t v = 0;
    if (q->tryPop(v)) {
      const auto p = static_cast<std::size_t>(v >> 32);
      const std::uint64_t i = v & 0xFFFFFFFFu;
      ordered = ordered && p < next.size() && i == next[p];
      if (p < next.size()) {
        next[p] = i + 1;
      }
      ++received;
    } else {
      cpuRelax();
    }
  }
  for (auto& t : producers) {
    t.join();
  }
  CHECK(ordered);  // cada produtor chega em ordem
  for (const auto n : next) {
    CHECK(n == kPerProducer);
  }
}

// ---------------------------------------------------------------------------
// core/log
// ---------------------------------------------------------------------------

namespace {

std::filesystem::path makeTempDir(const char* name) {
  const auto dir = std::filesystem::temp_directory_path() /
                   ("naar-test-" + std::string(name) + "-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(dir);
  return dir;
}

std::vector<std::string> readLines(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) {
    lines.push_back(line);
  }
  return lines;
}

}  // namespace

TEST_CASE("log: várias threads e códigos numéricos chegam ao arquivo") {
  const auto dir = makeTempDir("log");
  log::Config config;
  config.dir = dir;
  config.pollInterval = std::chrono::milliseconds(20);
  REQUIRE(log::start(config));

  constexpr int kThreads = 4;
  constexpr int kPerThread = 500;
  const std::uint64_t droppedBefore = log::droppedCount();
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([t] {
      log::setThreadName(("t" + std::to_string(t)).c_str());
      for (int i = 0; i < kPerThread; ++i) {
        log::info("mensagem {} da thread {}", i, t);
        if ((i & 63) == 0) {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
      }
    });
  }
  for (auto& t : threads) {
    t.join();
  }
  for (int i = 0; i < 100; ++i) {
    log::code(42, i, -i);
  }
  log::stop();
  REQUIRE(log::droppedCount() == droppedBefore);

  const auto lines = readLines(dir / "naar.log");
  int text = 0;
  int codes = 0;
  for (const auto& line : lines) {
    text += line.find("mensagem ") != std::string::npos ? 1 : 0;
    codes += line.find("código 42 ") != std::string::npos ? 1 : 0;
  }
  CHECK(text == kThreads * kPerThread);
  CHECK(codes == 100);
  // Linhas de outros testes (registradas antes do start) podem vir antes:
  // confere o formato na primeira desta.
  const auto mine = std::find_if(lines.begin(), lines.end(), [](const std::string& l) {
    return l.find("mensagem ") != std::string::npos;
  });
  REQUIRE(mine != lines.end());
  CHECK(mine->find("Z INFO  [t") != std::string::npos);
  std::filesystem::remove_all(dir);
}

TEST_CASE("log: arquivo rotativo respeita o tamanho e a quantidade") {
  const auto dir = makeTempDir("logrot");
  log::Config config;
  config.dir = dir;
  config.maxFileBytes = 4096;
  config.maxFiles = 3;
  config.pollInterval = std::chrono::milliseconds(5);
  REQUIRE(log::start(config));
  for (int i = 0; i < 2000; ++i) {
    log::info("linha de teste de rotação número {}", i);
    if ((i & 31) == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  log::stop();
  CHECK(std::filesystem::exists(dir / "naar.log"));
  CHECK(std::filesystem::exists(dir / "naar.1.log"));
  CHECK(std::filesystem::exists(dir / "naar.2.log"));
  CHECK_FALSE(std::filesystem::exists(dir / "naar.3.log"));
  for (const char* name : {"naar.1.log", "naar.2.log"}) {
    // Gira ao passar do limite: no máximo uma linha além dele.
    CHECK(std::filesystem::file_size(dir / name) < 4096 + 400);
  }
  // A última linha escrita está no arquivo atual.
  const auto lines = readLines(dir / "naar.log");
  REQUIRE_FALSE(lines.empty());
  CHECK(lines.back().find("número 1999") != std::string::npos);
  std::filesystem::remove_all(dir);
}

// ---------------------------------------------------------------------------
// core/rt_check (só em Debug: em Release o verificador não existe)
// ---------------------------------------------------------------------------

#if NAAR_RT_CHECK

namespace {

std::atomic<int> gViolations[4];

void countingHandler(rt::Violation v, const char*) noexcept {
  gViolations[static_cast<int>(v)].fetch_add(1, std::memory_order_relaxed);
}

int violations(rt::Violation v) {
  return gViolations[static_cast<int>(v)].load();
}

void resetViolations() {
  for (auto& v : gViolations) {
    v.store(0);
  }
}

void audioOnlyFunction() {
  NAAR_AUDIO_THREAD;
}

}  // namespace

TEST_CASE("rt_check: alocação, liberação e lock na thread de áudio são detectados") {
  resetViolations();
  const auto previous = rt::setViolationHandler(&countingHandler);
  Mutex mutex;
  int* volatile leaked = nullptr;

  std::thread audio([&] {
    rt::ScopedRealtimeThread realtime;
    leaked = new int(7);  // proibido
    delete leaked;        // proibido
    mutex.lock();         // proibido
    mutex.unlock();
    audioOnlyFunction();  // permitido aqui
  });
  audio.join();

  rt::setViolationHandler(previous);
  CHECK(violations(rt::Violation::Allocation) == 1);
  CHECK(violations(rt::Violation::Deallocation) == 1);
  CHECK(violations(rt::Violation::Lock) == 1);
  CHECK(violations(rt::Violation::NotRealtimeThread) == 0);
}

TEST_CASE("rt_check: fora da thread de áudio nada dispara, e NAAR_AUDIO_THREAD reclama") {
  resetViolations();
  const auto previous = rt::setViolationHandler(&countingHandler);
  Mutex mutex;
  std::thread ui([&] {
    auto* p = new int(1);
    delete p;
    mutex.lock();
    mutex.unlock();
    audioOnlyFunction();  // proibido fora da thread de áudio
  });
  ui.join();
  rt::setViolationHandler(previous);
  CHECK(violations(rt::Violation::Allocation) == 0);
  CHECK(violations(rt::Violation::Deallocation) == 0);
  CHECK(violations(rt::Violation::Lock) == 0);
  CHECK(violations(rt::Violation::NotRealtimeThread) == 1);
}

TEST_CASE("rt_check: filas e log::code não alocam na thread de áudio") {
  resetViolations();
  auto q = std::make_unique<SpscQueue<std::uint64_t, 64>>();
  auto mq = std::make_unique<MpscQueue<std::uint64_t, 64>>();
  const auto previous = rt::setViolationHandler(&countingHandler);
  std::thread audio([&] {
    rt::ScopedRealtimeThread realtime;
    std::uint64_t v = 0;
    for (std::uint64_t i = 0; i < 1000; ++i) {
      (void)q->tryPush(i);
      (void)q->tryPop(v);
      (void)mq->tryPush(i);
      (void)mq->tryPop(v);
    }
    log::code(7, 1, 2);
  });
  audio.join();
  rt::setViolationHandler(previous);
  CHECK(violations(rt::Violation::Allocation) == 0);
  CHECK(violations(rt::Violation::Deallocation) == 0);
  CHECK(violations(rt::Violation::Lock) == 0);
}

#endif  // NAAR_RT_CHECK
