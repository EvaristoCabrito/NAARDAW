#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fstream>
#include <semaphore>
#include <system_error>
#include <thread>

#include "core/mpsc_queue.h"

namespace naar::log {
namespace {

struct Record {
  std::int64_t timeNs = 0;  // 0 = carimbar ao tirar da fila
  std::int64_t a = 0;
  std::int64_t b = 0;
  std::uint32_t code = 0;
  std::uint16_t textLength = 0;
  Level level = Level::Info;
  bool hasText = false;
  char thread[16] = {};
  char text[kMaxTextBytes] = {};
};

constexpr std::size_t kQueueCapacity = 4096;

thread_local char tThreadName[16] = "?";

std::int64_t nowNs() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

class Writer {
 public:
  bool start(const Config& config) {
    stop();
    config_ = config;
    std::error_code ec;
    std::filesystem::create_directories(config_.dir, ec);
    rotateIfNeeded(true);
    if (!openFile()) {
      return false;
    }
    stopping_.store(false, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { run(); });
    return true;
  }

  void stop() {
    if (!thread_.joinable()) {
      return;
    }
    stopping_.store(true, std::memory_order_release);
    wake_.release();
    thread_.join();
    running_.store(false, std::memory_order_release);
    file_.close();
  }

  void push(const Record& record, bool wake) noexcept {
    if (!queue_.tryPush(record)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (wake && running_.load(std::memory_order_acquire)) {
      wake_.release();
    }
  }

  std::uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

 private:
  void run() {
    setThreadName("log");
    for (;;) {
      (void)wake_.try_acquire_for(config_.pollInterval);
      while (wake_.try_acquire()) {
      }
      drain();
      if (stopping_.load(std::memory_order_acquire)) {
        drain();
        break;
      }
    }
  }

  void drain() {
    Record record;
    bool wrote = false;
    while (queue_.tryPop(record)) {
      writeRecord(record);
      wrote = true;
    }
    const std::uint64_t dropped = dropped_.load(std::memory_order_relaxed);
    if (dropped != reportedDropped_) {
      Record note;
      note.timeNs = nowNs();
      note.level = Level::Warn;
      note.hasText = true;
      std::memcpy(note.thread, "log", 4);
      const auto r =
          std::format_to_n(note.text, kMaxTextBytes, "{} registros de log perdidos (fila cheia)",
                           dropped - reportedDropped_);
      note.textLength = static_cast<std::uint16_t>(r.out - note.text);
      reportedDropped_ = dropped;
      writeRecord(note);
      wrote = true;
    }
    if (wrote) {
      file_.flush();
    }
  }

  static const char* levelName(Level level) noexcept {
    switch (level) {
      case Level::Debug:
        return "DEBUG";
      case Level::Info:
        return "INFO ";
      case Level::Warn:
        return "WARN ";
      case Level::Error:
        return "ERRO ";
    }
    return "?    ";
  }

  void writeRecord(Record& record) {
    if (record.timeNs == 0) {
      record.timeNs = nowNs();
    }
    const std::chrono::sys_time<std::chrono::milliseconds> tp{
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::nanoseconds{record.timeNs})};
    char line[kMaxTextBytes + 128];
    std::format_to_n_result<char*> r{};
    const std::size_t room = sizeof(line) - 1;
    if (record.hasText) {
      r = std::format_to_n(line, room, "{:%FT%T}Z {} [{}] {}\n", tp, levelName(record.level),
                           record.thread, std::string_view(record.text, record.textLength));
    } else {
      r = std::format_to_n(line, room, "{:%FT%T}Z {} [{}] código {} a={} b={}\n", tp,
                           levelName(record.level), record.thread, record.code, record.a, record.b);
    }
    std::size_t length = static_cast<std::size_t>(r.out - line);
    if (static_cast<std::size_t>(r.size) > room) {
      line[room - 1] = '\n';  // linha truncada
      length = room;
    }
    file_.write(line, static_cast<std::streamsize>(length));
    bytes_ += length;
    if (bytes_ >= config_.maxFileBytes) {
      file_.close();
      rotateIfNeeded(false);
      openFile();
    }
  }

  std::filesystem::path pathFor(int index) const {
    if (index == 0) {
      return config_.dir / (config_.baseName + ".log");
    }
    return config_.dir / (config_.baseName + "." + std::to_string(index) + ".log");
  }

  // Desloca naar.log -> naar.1.log -> ... e apaga o mais antigo.
  void rotateIfNeeded(bool onlyIfFull) {
    std::error_code ec;
    const auto current = pathFor(0);
    if (onlyIfFull) {
      const auto size = std::filesystem::file_size(current, ec);
      if (ec || size < config_.maxFileBytes) {
        return;
      }
    }
    const int last = std::max(config_.maxFiles - 1, 0);
    std::filesystem::remove(pathFor(last), ec);
    for (int i = last - 1; i >= 0; --i) {
      std::filesystem::rename(pathFor(i), pathFor(i + 1), ec);
    }
    if (last == 0) {
      std::filesystem::remove(current, ec);
    }
  }

  bool openFile() {
    const auto path = pathFor(0);
    file_.open(path, std::ios::binary | std::ios::app);
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    bytes_ = ec ? 0 : size;
    return file_.is_open();
  }

  Config config_;
  MpscQueue<Record, kQueueCapacity> queue_;
  std::counting_semaphore<> wake_{0};
  std::atomic<bool> stopping_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::uint64_t> dropped_{0};
  std::uint64_t reportedDropped_ = 0;
  std::uint64_t bytes_ = 0;
  std::ofstream file_;
  std::thread thread_;
};

Writer gWriter;

void fillThread(Record& record) noexcept {
  std::memcpy(record.thread, tThreadName, sizeof(record.thread));
}

}  // namespace

bool start(const Config& config) {
  return gWriter.start(config);
}

void stop() {
  gWriter.stop();
}

void setThreadName(const char* name) noexcept {
  std::memset(tThreadName, 0, sizeof(tThreadName));
  if (name != nullptr) {
    std::memcpy(tThreadName, name, strnlen(name, sizeof(tThreadName) - 1));
  }
}

std::uint64_t droppedCount() noexcept {
  return gWriter.dropped();
}

namespace detail {
void pushText(Level level, const char* text, std::size_t length) noexcept {
  Record record;
  record.timeNs = nowNs();
  record.level = level;
  record.hasText = true;
  length = std::min(length, kMaxTextBytes);
  std::memcpy(record.text, text, length);
  record.textLength = static_cast<std::uint16_t>(length);
  fillThread(record);
  gWriter.push(record, true);
}
}  // namespace detail

void code(std::uint32_t code, std::int64_t a, std::int64_t b) noexcept {
  Record record;
  record.level = Level::Warn;
  record.code = code;
  record.a = a;
  record.b = b;
  fillThread(record);
  gWriter.push(record, false);
}

}  // namespace naar::log
