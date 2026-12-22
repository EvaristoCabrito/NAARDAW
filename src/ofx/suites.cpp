// Suítes de apoio do host OFX (seção 8): memória, várias threads e mensagens,
// e as propriedades do host. O host diz o próprio nome (NAAR) e nunca se passa
// por outro.

#include <ofxCore.h>
#include <ofxImageEffect.h>
#include <ofxMemory.h>
#include <ofxMessage.h>
#include <ofxMultiThread.h>
#include <ofxOpenGLRender.h>
#include <ofxParam.h>
#include <ofxParametricParam.h>
#include <ofxProperty.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/log.h"
#include "naar_version.h"
#include "ofx/gl.h"
#include "ofx/objects.h"
#include "ofx/overlay.h"
#include "ofx/plugin.h"

namespace naar::ofx {

namespace {

// --- Memória ----------------------------------------------------------------

OfxStatus memoryAlloc(void* /*handle*/, std::size_t bytes, void** data) {
  if (data == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *data = std::malloc(std::max<std::size_t>(bytes, 1));  // alinhado a 16 no x64
  return *data != nullptr ? kOfxStatOK : kOfxStatErrMemory;
}

OfxStatus memoryFree(void* data) {
  std::free(data);
  return kOfxStatOK;
}

const OfxMemorySuiteV1 kMemorySuite = {memoryAlloc, memoryFree};

// --- Várias threads ---------------------------------------------------------

// Grupo de threads do processo. multiThread divide os índices entre a thread
// que chamou e as do grupo; cada participante pega o próximo índice livre, e
// a chamada volta quando todos terminaram.
class Pool {
 public:
  static Pool& instance() {
    static Pool pool;
    return pool;
  }

  unsigned size() const { return static_cast<unsigned>(threads_.size()) + 1; }

  void run(OfxThreadFunctionV1 func, unsigned count, void* arg) {
    struct Batch {
      OfxThreadFunctionV1* func;
      unsigned count;
      void* arg;
      std::atomic<unsigned> next{0};
      std::atomic<unsigned> done{0};
      std::mutex mutex;
      std::condition_variable finished;
    };
    auto batch = std::make_shared<Batch>();
    batch->func = func;
    batch->count = count;
    batch->arg = arg;
    const auto work = [](const std::shared_ptr<Batch>& b) {
      for (unsigned i = b->next++; i < b->count; i = b->next++) {
        tIndex = i;
        tSpawned = true;
        b->func(i, b->count, b->arg);
        tSpawned = false;
        if (++b->done == b->count) {
          const std::lock_guard<std::mutex> lock(b->mutex);
          b->finished.notify_all();
        }
      }
    };
    const unsigned helpers = std::min(count - 1, static_cast<unsigned>(threads_.size()));
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      for (unsigned i = 0; i < helpers; ++i) {
        jobs_.emplace_back([batch, work] { work(batch); });
      }
    }
    wake_.notify_all();
    const bool wasSpawned = tSpawned;
    const unsigned wasIndex = tIndex;
    work(batch);
    tSpawned = wasSpawned;
    tIndex = wasIndex;
    std::unique_lock<std::mutex> lock(batch->mutex);
    batch->finished.wait(lock, [&] { return batch->done.load() == batch->count; });
  }

  static thread_local unsigned tIndex;
  static thread_local bool tSpawned;

 private:
  Pool() {
    const unsigned n = std::max(std::thread::hardware_concurrency(), 2u) - 1;
    for (unsigned i = 0; i < n; ++i) {
      threads_.emplace_back([this](const std::stop_token& stop) {
        log::setThreadName("ofx-pool");
        for (;;) {
          std::function<void()> job;
          {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [&] { return stop.stop_requested() || !jobs_.empty(); });
            if (jobs_.empty()) {
              return;
            }
            job = std::move(jobs_.front());
            jobs_.pop_front();
          }
          job();
        }
      });
    }
  }
  ~Pool() {
    for (std::jthread& t : threads_) {
      t.request_stop();
    }
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      jobs_.clear();
    }
    wake_.notify_all();
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> jobs_;
  std::vector<std::jthread> threads_;
};

thread_local unsigned Pool::tIndex = 0;
thread_local bool Pool::tSpawned = false;

OfxStatus multiThread(OfxThreadFunctionV1 func, unsigned int count, void* arg) {
  if (func == nullptr) {
    return kOfxStatErrBadHandle;
  }
  if (count == 0) {
    return kOfxStatOK;
  }
  if (count == 1 || Pool::tSpawned) {
    // Dentro de uma thread do grupo, em sequência (evita esperar a si mesmo).
    const bool wasSpawned = Pool::tSpawned;
    const unsigned wasIndex = Pool::tIndex;
    for (unsigned i = 0; i < count; ++i) {
      Pool::tIndex = i;
      Pool::tSpawned = true;
      func(i, count, arg);
    }
    Pool::tSpawned = wasSpawned;
    Pool::tIndex = wasIndex;
    return kOfxStatOK;
  }
  Pool::instance().run(func, count, arg);
  return kOfxStatOK;
}

OfxStatus multiThreadNumCPUs(unsigned int* count) {
  if (count == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *count = Pool::instance().size();
  return kOfxStatOK;
}

OfxStatus multiThreadIndex(unsigned int* index) {
  if (index == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *index = Pool::tSpawned ? Pool::tIndex : 0;
  return Pool::tSpawned ? kOfxStatOK : kOfxStatFailed;
}

int multiThreadIsSpawnedThread() {
  return Pool::tSpawned ? 1 : 0;
}

struct OfxMutex {
  std::recursive_mutex mutex;
};

OfxStatus mutexCreate(OfxMutexHandle* handle, int lockCount) {
  if (handle == nullptr) {
    return kOfxStatErrBadHandle;
  }
  auto* m = new OfxMutex;  // NOLINT(cppcoreguidelines-owning-memory): o plugin destrói
  for (int i = 0; i < lockCount; ++i) {
    m->mutex.lock();
  }
  *handle = reinterpret_cast<OfxMutexHandle>(m);
  return kOfxStatOK;
}

OfxStatus mutexDestroy(const OfxMutexHandle handle) {
  if (handle == nullptr) {
    return kOfxStatErrBadHandle;
  }
  delete reinterpret_cast<OfxMutex*>(handle);  // NOLINT(cppcoreguidelines-owning-memory)
  return kOfxStatOK;
}

OfxStatus mutexLock(const OfxMutexHandle handle) {
  if (handle == nullptr) {
    return kOfxStatErrBadHandle;
  }
  reinterpret_cast<OfxMutex*>(handle)->mutex.lock();
  return kOfxStatOK;
}

OfxStatus mutexUnLock(const OfxMutexHandle handle) {
  if (handle == nullptr) {
    return kOfxStatErrBadHandle;
  }
  reinterpret_cast<OfxMutex*>(handle)->mutex.unlock();
  return kOfxStatOK;
}

OfxStatus mutexTryLock(const OfxMutexHandle handle) {
  if (handle == nullptr) {
    return kOfxStatErrBadHandle;
  }
  return reinterpret_cast<OfxMutex*>(handle)->mutex.try_lock() ? kOfxStatOK : kOfxStatFailed;
}

const OfxMultiThreadSuiteV1 kMultiThreadSuite = {
    multiThread, multiThreadNumCPUs, multiThreadIndex, multiThreadIsSpawnedThread,
    mutexCreate, mutexDestroy,       mutexLock,        mutexUnLock,
    mutexTryLock};

// --- Mensagens --------------------------------------------------------------

std::string format(const char* fmt, va_list args) {
  if (fmt == nullptr) {
    return {};
  }
  char buffer[1024];
  std::vsnprintf(buffer, sizeof buffer, fmt, args);
  return buffer;
}

// Sem janela de pergunta nesta etapa: perguntas recebem "não".
OfxStatus report(void* /*handle*/, const char* type, const char* id, const std::string& text) {
  const std::string t = type != nullptr ? type : "";
  const char* name = id != nullptr ? id : "";
  if (t == kOfxMessageError || t == kOfxMessageFatal) {
    log::error("OFX {}: {}", name, text);
  } else if (t == kOfxMessageWarning) {
    log::warn("OFX {}: {}", name, text);
  } else {
    log::info("OFX {}: {}", name, text);
  }
  return t == kOfxMessageQuestion ? kOfxStatReplyNo : kOfxStatOK;
}

OfxStatus message(void* handle, const char* type, const char* id, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const std::string text = format(fmt, args);
  va_end(args);
  return report(handle, type, id, text);
}

OfxStatus setPersistentMessage(void* handle, const char* type, const char* id, const char* fmt,
                               ...) {
  va_list args;
  va_start(args, fmt);
  const std::string text = format(fmt, args);
  va_end(args);
  report(handle, type, id, text);
  return kOfxStatOK;
}

OfxStatus clearPersistentMessage(void* /*handle*/) {
  return kOfxStatOK;
}

const OfxMessageSuiteV1 kMessageSuiteV1 = {message};
const OfxMessageSuiteV2 kMessageSuiteV2 = {message, setPersistentMessage, clearPersistentMessage};

// --- Host -------------------------------------------------------------------

const void* fetchSuite(OfxPropertySetHandle /*host*/, const char* name, int version) {
  if (name == nullptr) {
    return nullptr;
  }
  const std::string n = name;
  if (n == kOfxPropertySuite && version == 1) {
    return PropertySet::suite();
  }
  if (n == kOfxImageEffectSuite && version == 1) {
    return imageEffectSuite();
  }
  if (n == kOfxParameterSuite && version == 1) {
    return parameterSuite();
  }
  if (n == kOfxInteractSuite && version == 1) {
    return interactSuite();
  }
  if (n == kOfxMemorySuite && version == 1) {
    return &kMemorySuite;
  }
  if (n == kOfxMultiThreadSuite && version == 1) {
    return &kMultiThreadSuite;
  }
  if (n == kOfxMessageSuite && version == 1) {
    return &kMessageSuiteV1;
  }
  if (n == kOfxMessageSuite && version == 2) {
    return &kMessageSuiteV2;
  }
  if (n == kOfxOpenGLRenderSuite && version == 1 && gl::info().available) {
    return openGlRenderSuite();
  }
  return nullptr;  // interação (etapa 9), paramétrico, linha do tempo
}

PropertySet makeHostProperties() {
  PropertySet p;
  p.addString(kOfxPropType, kOfxTypeImageEffectHost);
  p.addString(kOfxPropName, "com.unlimiteddatagames.naar");
  p.addString(kOfxPropLabel, NAAR_PRODUCT_NAME);
  p.addInts(kOfxPropVersion, {NAAR_VERSION_MAJOR, NAAR_VERSION_MINOR, NAAR_VERSION_PATCH});
  p.addString(kOfxPropVersionLabel, NAAR_VERSION);
  p.addInts(kOfxPropAPIVersion, {1, 4});
  p.addPointer(kOfxPropHostOSHandle, nullptr);
  p.addInt(kOfxImageEffectHostPropIsBackground, 0);
  p.addString(kOfxImageEffectHostPropNativeOrigin, kOfxHostNativeOriginBottomLeft);
  p.addInt(kOfxImageEffectPropSupportsOverlays, 1);
  p.addInt(kOfxImageEffectPropSupportsMultiResolution, 1);
  p.addInt(kOfxImageEffectPropSupportsTiles, 0);
  p.addInt(kOfxImageEffectPropTemporalClipAccess, 0);
  p.addStrings(kOfxImageEffectPropSupportedComponents,
               {kOfxImageComponentRGBA, kOfxImageComponentRGB, kOfxImageComponentAlpha}, true);
  p.addStrings(kOfxImageEffectPropSupportedContexts,
               {kOfxImageEffectContextFilter, kOfxImageEffectContextGenerator,
                kOfxImageEffectContextTransition, kOfxImageEffectContextGeneral},
               true);
  p.addStrings(kOfxImageEffectPropSupportedPixelDepths,
               {kOfxBitDepthFloat, kOfxBitDepthShort, kOfxBitDepthByte}, true);
  p.addInt(kOfxImageEffectPropSupportsMultipleClipDepths, 0);
  p.addInt(kOfxImageEffectPropSupportsMultipleClipPARs, 0);
  p.addInt(kOfxImageEffectPropSetableFrameRate, 0);
  p.addInt(kOfxImageEffectPropSetableFielding, 0);
  p.addInt(kOfxImageEffectInstancePropSequentialRender, 0);
  p.addInt(kOfxImageEffectPropRenderQualityDraft, 0);
  p.addString(kOfxImageEffectPropOpenGLRenderSupported, gl::info().available ? "true" : "false");
  p.addInt(kOfxParamHostPropSupportsCustomInteract, 0);
  p.addInt(kOfxParamHostPropSupportsCustomAnimation, 0);
  p.addInt(kOfxParamHostPropSupportsStringAnimation, 0);
  p.addInt(kOfxParamHostPropSupportsChoiceAnimation, 1);
  p.addInt(kOfxParamHostPropSupportsBooleanAnimation, 1);
  p.addInt(kOfxParamHostPropSupportsParametricAnimation, 0);
  p.addInt(kOfxParamHostPropMaxParameters, -1);
  p.addInt(kOfxParamHostPropMaxPages, 0);
  p.addInts(kOfxParamHostPropPageRowColumnCount, {0, 0});
  return p;
}

}  // namespace

OfxHost* hostStruct() {
  static PropertySet props = makeHostProperties();
  static OfxHost host = {props.handle(), fetchSuite};
  return &host;
}

}  // namespace naar::ofx
