#include "ofx/gl.h"

#include <windows.h>

#include <GL/gl.h>

#include <condition_variable>
#include <cstring>
#include <format>
#include <mutex>
#include <thread>

#include "core/log.h"

namespace naar::ofx::gl {

namespace {

// Do OpenGL 3.0 e do WGL_ARB_pixel_format / WGL_ARB_pbuffer: o gl.h do
// Windows para no 1.1.
constexpr GLenum kRgba32f = 0x8814;
constexpr GLenum kClampToEdge = 0x812F;
constexpr GLenum kFramebuffer = 0x8D40;
constexpr GLenum kColorAttachment0 = 0x8CE0;
constexpr GLenum kFramebufferComplete = 0x8CD5;
constexpr int kWglDrawToPbuffer = 0x202D;
constexpr int kWglSupportOpenGl = 0x2010;
constexpr int kWglPixelType = 0x2013;
constexpr int kWglTypeRgba = 0x202B;
constexpr int kWglColorBits = 0x2014;
constexpr int kWglAlphaBits = 0x201B;

using GenFramebuffers = void(APIENTRY*)(GLsizei, GLuint*);
using DeleteFramebuffers = void(APIENTRY*)(GLsizei, const GLuint*);
using BindFramebuffer = void(APIENTRY*)(GLenum, GLuint);
using FramebufferTexture2D = void(APIENTRY*)(GLenum, GLenum, GLenum, GLuint, GLint);
using CheckFramebufferStatus = GLenum(APIENTRY*)(GLenum);
using ChoosePixelFormatArb = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*);
using CreatePbufferArb = HANDLE(WINAPI*)(HDC, int, int, int, const int*);
using GetPbufferDcArb = HDC(WINAPI*)(HANDLE);
using ReleasePbufferDcArb = int(WINAPI*)(HANDLE, HDC);
using DestroyPbufferArb = BOOL(WINAPI*)(HANDLE);

// PROC é um ponteiro de função genérico; o tipo verdadeiro é o da extensão.
template <typename F>
F procAddress(const char* name) {
  const PROC p = wglGetProcAddress(name);
  F f = nullptr;
  static_assert(sizeof(f) == sizeof(p));
  std::memcpy(static_cast<void*>(&f), static_cast<const void*>(&p), sizeof(f));
  return f;
}

struct Api {
  GenFramebuffers genFramebuffers = nullptr;
  DeleteFramebuffers deleteFramebuffers = nullptr;
  BindFramebuffer bindFramebuffer = nullptr;
  FramebufferTexture2D framebufferTexture2D = nullptr;
  CheckFramebufferStatus checkFramebufferStatus = nullptr;
  CreatePbufferArb createPbuffer = nullptr;
  GetPbufferDcArb getPbufferDc = nullptr;
  ReleasePbufferDcArb releasePbufferDc = nullptr;
  DestroyPbufferArb destroyPbuffer = nullptr;
};

// A janela oculta que dá o dispositivo aos pbuffers. Fica numa thread
// própria, que atende as mensagens enquanto o programa roda: uma janela de
// topo que não atende trava quem manda mensagem a todas as janelas.
class Loader {
 public:
  static Loader& get() {
    static Loader loader;
    return loader;
  }
  Loader(const Loader&) = delete;
  Loader& operator=(const Loader&) = delete;

  Info info;
  Api api;
  HDC windowDc = nullptr;
  int pixelFormat = 0;
  std::mutex mutex;  // criar e destruir pbuffers

 private:
  Loader() {
    thread_ = std::thread([this] { run(); });
    std::unique_lock<std::mutex> lock(readyMutex_);
    readyChanged_.wait(lock, [this] { return ready_; });
  }
  ~Loader() {
    if (thread_.joinable()) {
      PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
      thread_.join();
    }
  }

  void announce() {
    {
      const std::lock_guard<std::mutex> lock(readyMutex_);
      ready_ = true;
    }
    readyChanged_.notify_all();
  }

  void run() {
    threadId_ = GetCurrentThreadId();
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // cria a fila
    HWND window = open();
    announce();
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (window != nullptr) {
      DestroyWindow(window);
    }
  }

  HWND open() {
    HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = module;
    wc.lpszClassName = L"NAAR.OpenGL";
    RegisterClassW(&wc);
    // Nunca aparece: sem WS_VISIBLE e sem ShowWindow.
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"NAAR OpenGL", WS_POPUP, 0,
                                  0, 1, 1, nullptr, nullptr, module, nullptr);
    if (window == nullptr) {
      info.reason = "janela do OpenGL não abriu";
      return nullptr;
    }
    windowDc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    const int format = ChoosePixelFormat(windowDc, &pfd);
    if (format == 0 || SetPixelFormat(windowDc, format, &pfd) == FALSE) {
      info.reason = "sem formato de pixel OpenGL";
      return window;
    }
    HGLRC rc = wglCreateContext(windowDc);
    if (rc == nullptr || wglMakeCurrent(windowDc, rc) == FALSE) {
      info.reason = "contexto OpenGL não abriu";
      if (rc != nullptr) {
        wglDeleteContext(rc);
      }
      return window;
    }
    load();
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(rc);
    if (info.available) {
      log::info("OpenGL para o OFX: {} ({}, {})", info.renderer, info.vendor, info.version);
    } else {
      log::info("OFX sem OpenGL: {}", info.reason);
    }
    return window;
  }

  void load() {
    const auto text = [](GLenum name) {
      const auto* s = reinterpret_cast<const char*>(glGetString(name));  // NOLINT: texto do GL
      return s != nullptr ? std::string(s) : std::string();
    };
    info.vendor = text(GL_VENDOR);
    info.renderer = text(GL_RENDERER);
    info.version = text(GL_VERSION);
    int major = 0;
    if (!info.version.empty() && info.version[0] >= '0' && info.version[0] <= '9') {
      major = info.version[0] - '0';
    }
    if (major < 3) {
      info.reason = std::format("OpenGL {} (precisa do 3.0): {}", info.version, info.renderer);
      return;
    }
    api.genFramebuffers = procAddress<GenFramebuffers>("glGenFramebuffers");
    api.deleteFramebuffers = procAddress<DeleteFramebuffers>("glDeleteFramebuffers");
    api.bindFramebuffer = procAddress<BindFramebuffer>("glBindFramebuffer");
    api.framebufferTexture2D = procAddress<FramebufferTexture2D>("glFramebufferTexture2D");
    api.checkFramebufferStatus = procAddress<CheckFramebufferStatus>("glCheckFramebufferStatus");
    const auto choose = procAddress<ChoosePixelFormatArb>("wglChoosePixelFormatARB");
    api.createPbuffer = procAddress<CreatePbufferArb>("wglCreatePbufferARB");
    api.getPbufferDc = procAddress<GetPbufferDcArb>("wglGetPbufferDCARB");
    api.releasePbufferDc = procAddress<ReleasePbufferDcArb>("wglReleasePbufferDCARB");
    api.destroyPbuffer = procAddress<DestroyPbufferArb>("wglDestroyPbufferARB");
    if (api.genFramebuffers == nullptr || api.deleteFramebuffers == nullptr ||
        api.bindFramebuffer == nullptr || api.framebufferTexture2D == nullptr ||
        api.checkFramebufferStatus == nullptr) {
      info.reason = "OpenGL sem framebuffers";
      return;
    }
    if (choose == nullptr || api.createPbuffer == nullptr || api.getPbufferDc == nullptr ||
        api.releasePbufferDc == nullptr || api.destroyPbuffer == nullptr) {
      info.reason = "OpenGL sem WGL_ARB_pbuffer";
      return;
    }
    const int attribs[] = {kWglDrawToPbuffer,
                           1,
                           kWglSupportOpenGl,
                           1,
                           kWglPixelType,
                           kWglTypeRgba,
                           kWglColorBits,
                           32,
                           kWglAlphaBits,
                           8,
                           0};
    UINT count = 0;
    if (choose(windowDc, attribs, nullptr, 1, &pixelFormat, &count) == FALSE || count == 0) {
      info.reason = "OpenGL sem formato de pixel para pbuffer";
      return;
    }
    info.available = true;
  }

  std::thread thread_;
  DWORD threadId_ = 0;
  std::mutex readyMutex_;
  std::condition_variable readyChanged_;
  bool ready_ = false;
};

}  // namespace

const Info& info() {
  return Loader::get().info;
}

std::unique_ptr<Context> Context::create(std::string* error) {
  Loader& l = Loader::get();
  if (!l.info.available) {
    *error = l.info.reason;
    return nullptr;
  }
  std::unique_ptr<Context> c(new Context);  // NOLINT: construtor privado
  {
    const std::lock_guard<std::mutex> lock(l.mutex);
    const int none[] = {0};
    HANDLE pbuffer = l.api.createPbuffer(l.windowDc, l.pixelFormat, 1, 1, none);
    if (pbuffer == nullptr) {
      *error = std::format("pbuffer OpenGL não abriu ({})", GetLastError());
      return nullptr;
    }
    c->pbuffer_ = pbuffer;
    c->dc_ = l.api.getPbufferDc(pbuffer);
  }
  HGLRC rc = c->dc_ != nullptr ? wglCreateContext(static_cast<HDC>(c->dc_)) : nullptr;
  if (rc == nullptr) {
    *error = std::format("contexto OpenGL não abriu ({})", GetLastError());
    return nullptr;
  }
  c->rc_ = rc;
  return c;
}

Context::~Context() {
  Loader& l = Loader::get();
  if (rc_ != nullptr) {
    // Apagar o contexto apaga as texturas e o framebuffer dele.
    wglDeleteContext(static_cast<HGLRC>(rc_));
  }
  const std::lock_guard<std::mutex> lock(l.mutex);
  if (dc_ != nullptr) {
    l.api.releasePbufferDc(pbuffer_, static_cast<HDC>(dc_));
  }
  if (pbuffer_ != nullptr) {
    l.api.destroyPbuffer(pbuffer_);
  }
}

Context::Scope::Scope(Context& context)
    : previousDc_(wglGetCurrentDC()), previousRc_(wglGetCurrentContext()) {
  ok_ = wglMakeCurrent(static_cast<HDC>(context.dc_), static_cast<HGLRC>(context.rc_)) != FALSE;
}

Context::Scope::~Scope() {
  wglMakeCurrent(static_cast<HDC>(previousDc_), static_cast<HGLRC>(previousRc_));
}

unsigned Context::upload(const video::CpuImage& image) {
  GLuint texture = 0;
  glGetError();  // limpa erros antigos
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, kClampToEdge);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, kClampToEdge);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(kRgba32f), image.width, image.height, 0,
               GL_RGBA, GL_FLOAT, image.pixels.data());
  glBindTexture(GL_TEXTURE_2D, 0);
  if (glGetError() != GL_NO_ERROR) {
    glDeleteTextures(1, &texture);
    return 0;
  }
  return texture;
}

void Context::destroy(unsigned texture) {
  const GLuint t = texture;
  glDeleteTextures(1, &t);
}

unsigned Context::beginOutput(int w, int h) {
  const Api& api = Loader::get().api;
  if (framebuffer_ == 0) {
    api.genFramebuffers(1, &framebuffer_);
  }
  api.bindFramebuffer(kFramebuffer, framebuffer_);
  if (output_ == 0 || outputWidth_ != w || outputHeight_ != h) {
    if (output_ != 0) {
      const GLuint old = output_;
      glDeleteTextures(1, &old);
    }
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(kRgba32f), w, h, 0, GL_RGBA, GL_FLOAT,
                 nullptr);
    glBindTexture(GL_TEXTURE_2D, 0);
    api.framebufferTexture2D(kFramebuffer, kColorAttachment0, GL_TEXTURE_2D, texture, 0);
    output_ = texture;
    outputWidth_ = w;
    outputHeight_ = h;
  }
  if (api.checkFramebufferStatus(kFramebuffer) != kFramebufferComplete) {
    api.bindFramebuffer(kFramebuffer, 0);
    return 0;
  }
  glViewport(0, 0, w, h);
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0.0, w, 0.0, h, -1.0, 1.0);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  return output_;
}

void Context::project(double w, double h) {
  glMatrixMode(GL_PROJECTION);
  glLoadIdentity();
  glOrtho(0.0, w, 0.0, h, -1.0, 1.0);
  glMatrixMode(GL_MODELVIEW);
  glLoadIdentity();
}

void Context::readOutput(video::CpuImage* out, int x, int y) {
  glPixelStorei(GL_PACK_ALIGNMENT, 4);
  glPixelStorei(GL_PACK_ROW_LENGTH, out->width);
  glReadPixels(0, 0, outputWidth_, outputHeight_, GL_RGBA, GL_FLOAT,
               out->row(y) + static_cast<std::size_t>(x) * 4);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
}

void Context::endOutput() {
  Loader::get().api.bindFramebuffer(kFramebuffer, 0);
  glBindTexture(GL_TEXTURE_2D, 0);
  glFinish();
}

}  // namespace naar::ofx::gl
