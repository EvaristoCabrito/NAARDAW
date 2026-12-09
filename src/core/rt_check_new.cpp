// Substituição global de operator new/delete para o verificador da thread de
// áudio (seção 13). Compilada como biblioteca OBJECT (naar_rtcheck) e ligada
// diretamente em cada executável, para que o linker use estas definições no
// lugar das da CRT. Só tem efeito em Debug (NAAR_RT_CHECK=1).

#include "core/rt_check.h"

#if NAAR_RT_CHECK

#include <cstdlib>
#include <new>

#if defined(_MSC_VER)
#include <malloc.h>
#endif

namespace {

void checkAlloc() noexcept {
  if (naar::rt::isRealtimeThread()) {
    naar::rt::reportViolation(naar::rt::Violation::Allocation, "operator new");
  }
}

void checkFree(void* p) noexcept {
  if (p != nullptr && naar::rt::isRealtimeThread()) {
    naar::rt::reportViolation(naar::rt::Violation::Deallocation, "operator delete");
  }
}

void* allocPlain(std::size_t size) noexcept {
  checkAlloc();
  return std::malloc(size == 0 ? 1 : size);
}

void* allocAligned(std::size_t size, std::align_val_t align) noexcept {
  checkAlloc();
  const auto a = static_cast<std::size_t>(align);
#if defined(_MSC_VER)
  return _aligned_malloc(size == 0 ? 1 : size, a);
#else
  const std::size_t rounded = ((size == 0 ? 1 : size) + a - 1) / a * a;
  return std::aligned_alloc(a, rounded);
#endif
}

void freePlain(void* p) noexcept {
  checkFree(p);
  std::free(p);
}

void freeAligned(void* p) noexcept {
  checkFree(p);
#if defined(_MSC_VER)
  _aligned_free(p);
#else
  std::free(p);
#endif
}

void* allocOrThrow(std::size_t size) {
  for (;;) {
    if (void* p = allocPlain(size)) {
      return p;
    }
    std::new_handler handler = std::get_new_handler();
    if (handler == nullptr) {
      throw std::bad_alloc();
    }
    handler();
  }
}

void* allocAlignedOrThrow(std::size_t size, std::align_val_t align) {
  for (;;) {
    if (void* p = allocAligned(size, align)) {
      return p;
    }
    std::new_handler handler = std::get_new_handler();
    if (handler == nullptr) {
      throw std::bad_alloc();
    }
    handler();
  }
}

}  // namespace

void* operator new(std::size_t size) {
  return allocOrThrow(size);
}
void* operator new[](std::size_t size) {
  return allocOrThrow(size);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
  return allocPlain(size);
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
  return allocPlain(size);
}
void* operator new(std::size_t size, std::align_val_t a) {
  return allocAlignedOrThrow(size, a);
}
void* operator new[](std::size_t size, std::align_val_t a) {
  return allocAlignedOrThrow(size, a);
}
void* operator new(std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
  return allocAligned(size, a);
}
void* operator new[](std::size_t size, std::align_val_t a, const std::nothrow_t&) noexcept {
  return allocAligned(size, a);
}

void operator delete(void* p) noexcept {
  freePlain(p);
}
void operator delete[](void* p) noexcept {
  freePlain(p);
}
void operator delete(void* p, std::size_t) noexcept {
  freePlain(p);
}
void operator delete[](void* p, std::size_t) noexcept {
  freePlain(p);
}
void operator delete(void* p, const std::nothrow_t&) noexcept {
  freePlain(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept {
  freePlain(p);
}
void operator delete(void* p, std::align_val_t) noexcept {
  freeAligned(p);
}
void operator delete[](void* p, std::align_val_t) noexcept {
  freeAligned(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept {
  freeAligned(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept {
  freeAligned(p);
}
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept {
  freeAligned(p);
}
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept {
  freeAligned(p);
}

#endif  // NAAR_RT_CHECK
