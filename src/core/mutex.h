#pragma once

// Mutex do projeto. Todo código próprio DEVE usar naar::Mutex no lugar de
// std::mutex: em Debug ele reporta Violation::Lock quando travado dentro da
// thread de áudio (ver core/rt_check.h). Em Release é só um std::mutex.

#include <mutex>

#include "core/rt_check.h"

namespace naar {

class Mutex {
 public:
  void lock() {
#if NAAR_RT_CHECK
    if (rt::isRealtimeThread()) {
      rt::reportViolation(rt::Violation::Lock, "naar::Mutex::lock");
    }
#endif
    mutex_.lock();
  }

  bool try_lock() {
#if NAAR_RT_CHECK
    if (rt::isRealtimeThread()) {
      rt::reportViolation(rt::Violation::Lock, "naar::Mutex::try_lock");
    }
#endif
    return mutex_.try_lock();
  }

  void unlock() { mutex_.unlock(); }

 private:
  std::mutex mutex_;
};

}  // namespace naar
