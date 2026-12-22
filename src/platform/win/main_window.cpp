#include "platform/win/main_window.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/log.h"
#include "core/profile.h"
#include "platform/win/d3d11_device.h"
#include "platform/win/paths.h"
#include "platform/win/process_stats.h"
#include "ui/app.h"
#include "ui/studio.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace naar::platform {
namespace {

// Pedido de redesenho vindo de tarefas de fundo (seção 10).
constexpr UINT kMsgRedraw = WM_APP + 1;
// A thread de criação do dispositivo D3D11 terminou (wParam = 1 se deu certo).
constexpr UINT kMsgDeviceReady = WM_APP + 2;
// O estúdio tem ações que abrem caixas do Windows: rodam fora de um quadro.
constexpr UINT kMsgDeferred = WM_APP + 3;

constexpr UINT_PTR kPerfTimer = 1;
constexpr UINT_PTR kIdleTimer = 2;
// Estúdio: idle() dos plugins, grafo, salvamento automático e medidores. O
// intervalo vem de Studio::timerIntervalMs() (sem temporizador quando parado).
constexpr UINT_PTR kStudioTimer = 3;
constexpr UINT kPerfIntervalMs = 500;

// Um quadro por evento, mais 2 para as animações do ImGui assentarem.
constexpr int kFramesPerEvent = 3;

constexpr int kDefaultWidth = 1280;
constexpr int kDefaultHeight = 800;
constexpr float kBaseFontSize = 16.0f;
constexpr wchar_t kWindowClass[] = L"NaarMainWindow";

bool isInputMessage(UINT msg) {
  return (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) ||
         (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_MOUSELEAVE ||
         msg == WM_NCMOUSELEAVE || msg == WM_SETFOCUS || msg == WM_KILLFOCUS ||
         msg == WM_ACTIVATE || msg == WM_INPUTLANGCHANGE;
}

double toMiB(std::uint64_t bytes) {
  return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

// Grava medições como um objeto JSON plano.
bool writeMeasurement(const std::filesystem::path& path,
                      std::initializer_list<std::pair<const char*, double>> numbers,
                      std::initializer_list<std::pair<const char*, std::string>> strings) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    log::error("Não foi possível gravar a medição em {}", toUtf8(path.wstring()));
    return false;
  }
  std::string text = "{\n";
  bool first = true;
  for (const auto& [key, value] : numbers) {
    text += std::format("{}  \"{}\": {}", first ? "" : ",\n", key, value);
    first = false;
  }
  for (const auto& [key, value] : strings) {
    std::string escaped;
    for (const char ch : value) {
      if (ch == '"' || ch == '\\') {
        escaped += '\\';
      }
      escaped += ch;
    }
    text += std::format("{}  \"{}\": \"{}\"", first ? "" : ",\n", key, escaped);
    first = false;
  }
  text += "\n}\n";
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  return static_cast<bool>(out);
}

class MainWindow {
 public:
  explicit MainWindow(const MainWindowOptions& options) : options_(options) {
    if (options_.measureOut.empty()) {
      options_.measureOut = dataDir() / L"medicao.json";
    }
  }

  int run(HINSTANCE instance) {
    log::info("Abertura: laço da janela em {:.1f} ms", msSinceProcessStart());
    if (!createWindow(instance)) {
      shutdown();
      return 1;
    }
    // A janela aparece já pintada no tema enquanto o driver inicia o D3D11
    // numa thread própria (a criação do dispositivo pode levar centenas de ms).
    // Só a criação do dispositivo sai da thread da interface: swap chain e
    // ImGui são criados aqui, quando o dispositivo fica pronto.
    deviceThread_ = std::thread([this] {
      log::setThreadName("gpu-init");
      const bool ok = gfx_.create();
      PostMessageW(hwnd_, kMsgDeviceReady, ok ? 1 : 0, 0);
    });
    // Medições e testes não tomam o foco de quem está usando o computador. A
    // de áudio, que pode durar 10 minutos e não depende de quadros, nem ocupa
    // a tela: abre minimizada (D-047).
    int show = SW_SHOWDEFAULT;
    if (options_.studio.measure.seconds > 0) {
      show = SW_SHOWMINNOACTIVE;
    } else if (options_.studio.automatic) {
      show = SW_SHOWNOACTIVATE;
    }
    ShowWindow(hwnd_, show);
    UpdateWindow(hwnd_);
    windowShownMs_ = msSinceProcessStart();
    log::info("Abertura: janela visível em {:.1f} ms", windowShownMs_);
    // Configurações e cache de plugins: enquanto o driver inicia o D3D11.
    HWND hwnd = hwnd_;
    studio_ = std::make_unique<ui::Studio>(hwnd_, dataDir(),
                                           [hwnd] { PostMessageW(hwnd, kMsgRedraw, 0, 0); });
    studio_->start(options_.studio);
    DragAcceptFiles(hwnd_, TRUE);
    if (studio_->quitRequested()) {
      PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
    updateStudioTimer();

    int exitCode = 0;
    for (;;) {
      if (framesPending_ == 0) {
        // Parado e sem entrada: a thread fica bloqueada aqui (seção 10).
        if (options_.measureIdleSeconds > 0 && !idleStarted_ && firstFrameDone_) {
          startIdleMeasurement();
        }
        MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        ++wakeups_;
      }
      MSG msg;
      bool quit = false;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
          exitCode = static_cast<int>(msg.wParam);
          quit = true;
          break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
      if (quit) {
        break;
      }
      if (framesPending_ > 0) {
        --framesPending_;
        renderFrame();
      }
    }
    shutdown();
    return exitCode;
  }

 private:
  static LRESULT CALLBACK wndProcThunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // O Win32 passa ponteiros em LPARAM/LONG_PTR: a conversão é inevitável.
    if (msg == WM_NCCREATE) {
      // NOLINTNEXTLINE(performance-no-int-to-ptr)
      const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return self != nullptr ? self->wndProc(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
  }

  LRESULT wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (isInputMessage(msg)) {
      requestFrames(kFramesPerEvent);
    }
    if (imguiReady_) {
      if (const LRESULT handled = ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) {
        return handled;
      }
    }
    switch (msg) {
      case WM_SIZE:
        minimized_ = wp == SIZE_MINIMIZED;
        if (!minimized_ && swapReady_) {
          swap_.resize(LOWORD(lp), HIWORD(lp));
          requestFrames(kFramesPerEvent);
          if (inSizeMove_) {
            renderFrame();  // o laço modal de redimensionamento não volta ao nosso laço
          }
        }
        return 0;
      case WM_ENTERSIZEMOVE:
        inSizeMove_ = true;
        return 0;
      case WM_EXITSIZEMOVE:
        inSizeMove_ = false;
        return 0;
      case WM_DPICHANGED: {
        const auto* r = reinterpret_cast<const RECT*>(lp);  // NOLINT(performance-no-int-to-ptr)
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        if (imguiReady_) {
          app_.applyStyle(static_cast<float>(HIWORD(wp)) / USER_DEFAULT_SCREEN_DPI);
        }
        log::info("DPI mudou para {}", HIWORD(wp));
        requestFrames(kFramesPerEvent);
        return 0;
      }
      case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);  // NOLINT(performance-no-int-to-ptr)
        const float scale = dpiScale(hwnd);
        info->ptMinTrackSize.x = static_cast<LONG>(640 * scale);
        info->ptMinTrackSize.y = static_cast<LONG>(400 * scale);
        return 0;
      }
      case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        requestFrames(1);
        return 0;
      }
      case WM_ERASEBKGND:
        if (!imguiReady_) {
          break;  // pinta o fundo do tema (pincel da classe) até o D3D11 ficar pronto
        }
        return 1;
      case kMsgDeviceReady:
        onDeviceReady(wp != 0);
        return 0;
      case WM_DEVICECHANGE:
        // DBT_DEVNODES_CHANGED vai a toda janela de nível superior: um teclado
        // MIDI ou uma interface USB entrou ou saiu.
        if (studio_ != nullptr) {
          studio_->devicesChanged();
          requestFrames(1);
        }
        return TRUE;
      case WM_TIMER:
        if (wp == kPerfTimer) {
          samplePerf();
          requestFrames(1);
        } else if (wp == kIdleTimer) {
          KillTimer(hwnd, kIdleTimer);
          finishIdleMeasurement();
        } else if (wp == kStudioTimer && studio_ != nullptr) {
          if (studio_->idle()) {
            requestFrames(1);
          }
          if (studio_->quitRequested()) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
          }
          afterStudioCall();
        }
        return 0;
      case kMsgRedraw:
        requestFrames(1);
        updateStudioTimer();
        return 0;
      case kMsgDeferred:
        if (studio_ != nullptr) {
          studio_->runDeferred();
          requestFrames(kFramesPerEvent);
          updateStudioTimer();
        }
        return 0;
      case WM_DROPFILES: {
        auto* drop = reinterpret_cast<HDROP>(wp);  // NOLINT(performance-no-int-to-ptr)
        POINT pt{};
        DragQueryPoint(drop, &pt);
        std::vector<std::filesystem::path> files;
        const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
          const UINT len = DragQueryFileW(drop, i, nullptr, 0);
          std::wstring name(len, L'\0');
          DragQueryFileW(drop, i, name.data(), len + 1);
          files.emplace_back(name);
        }
        DragFinish(drop);
        if (studio_ != nullptr) {
          SetForegroundWindow(hwnd);
          studio_->dropFiles(files, pt);
          requestFrames(kFramesPerEvent);
          afterStudioCall();
        }
        return 0;
      }
      case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU) {
          return 0;  // Alt sozinho não abre o menu do sistema
        }
        if ((wp & 0xFFF0) == SC_CLOSE) {
          // Botão fechar, Alt+F4 ou a barra de tarefas: distingue no log o
          // fechamento por quem usa o computador do fim de uma medição.
          log::info("Janela fechada pelo usuário");
        }
        break;
      case WM_CLOSE:
        if (studio_ != nullptr) {
          if (!studio_->confirmClose()) {
            return 0;  // o usuário cancelou
          }
          studio_->shutdown();  // editores e áudio saem antes da janela dona
        }
        DestroyWindow(hwnd);
        return 0;
      case WM_DESTROY:
        swapReady_ = false;
        PostQuitMessage(0);
        return 0;
      default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  static float dpiScale(HWND hwnd) {
    const UINT dpi = hwnd != nullptr ? GetDpiForWindow(hwnd) : GetDpiForSystem();
    return static_cast<float>(dpi) / USER_DEFAULT_SCREEN_DPI;
  }

  void requestFrames(int count) { framesPending_ = std::max(framesPending_, count); }

  bool createWindow(HINSTANCE instance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MainWindow::wndProcThunk;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // Ícone 1 do naar.exe (app/version_info.rc), nos tamanhos do sistema.
    wc.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                             GetSystemMetrics(SM_CXICON),
                                             GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (wc.hIcon == nullptr) {
      wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    }
    wc.lpszClassName = kWindowClass;
    // Mesma cor do fundo do ImGui; o sistema apaga o pincel com a classe.
    wc.hbrBackground = CreateSolidBrush(RGB(20, 20, 23));
    if (RegisterClassExW(&wc) == 0) {
      log::error("RegisterClassExW falhou ({})", GetLastError());
      return false;
    }
    const UINT dpi = GetDpiForSystem();
    const DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, MulDiv(kDefaultWidth, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI),
            MulDiv(kDefaultHeight, static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI)};
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);
    hwnd_ =
        CreateWindowExW(0, kWindowClass, L"NAAR", style, CW_USEDEFAULT, CW_USEDEFAULT,
                        rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, instance, this);
    if (hwnd_ == nullptr) {
      log::error("CreateWindowExW falhou ({})", GetLastError());
      return false;
    }
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    return true;
  }

  void onDeviceReady(bool deviceOk) {
    if (deviceThread_.joinable()) {
      deviceThread_.join();
    }
    if (!deviceOk || !swap_.create(gfx_, hwnd_)) {
      MessageBoxW(hwnd_, L"Não foi possível iniciar o Direct3D 11.", L"NAAR", MB_ICONERROR);
      PostQuitMessage(1);
      return;
    }
    swapReady_ = true;
    log::info("Abertura: D3D11 pronto em {:.1f} ms", msSinceProcessStart());
    if (studio_ != nullptr) {
      studio_->setGraphics(&gfx_);
    }
    if (!initImGui()) {
      PostQuitMessage(1);
      return;
    }
    log::info("Abertura: ImGui pronto em {:.1f} ms", msSinceProcessStart());
    requestFrames(kFramesPerEvent);
  }

  bool initImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    iniPath_ = toUtf8((dataDir() / L"interface.ini").wstring());
    io.IniFilename = iniPath_.c_str();
    io.LogFilename = nullptr;
    if (!ImGui_ImplWin32_Init(hwnd_) || !ImGui_ImplDX11_Init(gfx_.device(), gfx_.context())) {
      log::error("Falha ao iniciar os backends do ImGui");
      return false;
    }
    imguiBackendsReady_ = true;
    if (!loadFont()) {
      MessageBoxW(hwnd_, L"Nenhuma fonte do sistema encontrada em C:\\Windows\\Fonts.", L"NAAR",
                  MB_ICONERROR);
      return false;
    }
    app_.applyStyle(dpiScale(hwnd_));
    perf_.gpuName = gfx_.adapterName();
    imguiReady_ = true;
    return true;
  }

  // Fonte do sistema; nenhuma fonte embutida no binário (seção 10).
  bool loadFont() {
    const std::filesystem::path dir = fontsDir();
    for (const wchar_t* name : {L"segoeui.ttf", L"arial.ttf", L"tahoma.ttf"}) {
      const std::filesystem::path path = dir / name;
      std::error_code ec;
      if (!std::filesystem::exists(path, ec)) {
        continue;
      }
      if (ImGui::GetIO().Fonts->AddFontFromFileTTF(toUtf8(path.wstring()).c_str(), kBaseFontSize) !=
          nullptr) {
        if (name != std::wstring_view(L"segoeui.ttf")) {
          log::warn("Segoe UI não encontrada; usando {}", toUtf8(name));
        }
        return true;
      }
    }
    log::error("Nenhuma fonte encontrada em {}", toUtf8(dir.wstring()));
    return false;
  }

  void renderFrame() {
    if (!imguiReady_ || minimized_ || !swapReady_) {
      return;
    }
    NAAR_ZONE;
    swap_.waitForNextFrame();
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    const unsigned dockspace = app_.drawFrame(perf_);
    if (studio_ != nullptr) {
      studio_->draw(dockspace);
    }
    app_.drawMenuBar();
    ImGui::Render();

    {
      // As threads de vídeo usam o mesmo contexto imediato: a sequência do
      // desenho não se mistura com a delas (seção 7).
      const DeviceLock lock(gfx_.multithread());
      ID3D11DeviceContext* ctx = gfx_.context();
      ID3D11RenderTargetView* rtv = swap_.renderTarget();
      const float clear[4] = {0.08f, 0.08f, 0.09f, 1.0f};
      ctx->OMSetRenderTargets(1, &rtv, nullptr);
      ctx->ClearRenderTargetView(rtv, clear);
      ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }

    LARGE_INTEGER t1;
    LARGE_INTEGER freq;
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    recordFrameTime(1000.0 * static_cast<double>(t1.QuadPart - t0.QuadPart) /
                    static_cast<double>(freq.QuadPart));

    const SwapChain::PresentResult result = swap_.present();
    ++framesDrawn_;
    perf_.framesDrawn = framesDrawn_;
    NAAR_FRAME_MARK;

    if (result == SwapChain::PresentResult::DeviceLost) {
      recoverDeviceLost();
      return;
    }
    if (!firstFrameDone_) {
      onFirstFrame();
    }
    if (studio_ != nullptr && studio_->quitRequested()) {
      PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
    if (studio_ != nullptr && studio_->wantsEveryFrame()) {
      requestFrames(1);  // vídeo tocando: o próximo quadro sai no próximo vsync
    }
    updatePerfTimer();
    afterStudioCall();
  }

  // Depois de algo que pode mudar o estúdio: título, ações adiadas e temporizador.
  void afterStudioCall() {
    if (studio_ == nullptr) {
      return;
    }
    const std::wstring title = studio_->windowTitle();
    if (title != title_) {
      title_ = title;
      SetWindowTextW(hwnd_, title_.c_str());
    }
    if (studio_->hasDeferred()) {
      PostMessageW(hwnd_, kMsgDeferred, 0, 0);
    }
    updateStudioTimer();
  }

  // O temporizador da trilha só existe enquanto há algo vivo (plugin, áudio,
  // varredura ou medição); parado, a thread da interface dorme (seção 10).
  void updateStudioTimer() {
    const unsigned ms = studio_ != nullptr ? studio_->timerIntervalMs() : 0;
    if (ms == studioTimerMs_) {
      return;
    }
    if (ms == 0) {
      KillTimer(hwnd_, kStudioTimer);
    } else {
      SetTimer(hwnd_, kStudioTimer, ms, nullptr);  // troca o intervalo se já existe
    }
    studioTimerMs_ = ms;
  }

  // Perda de dispositivo: recria dispositivo, swap chain e recursos do ImGui
  // sem fechar o programa (seção 7).
  void recoverDeviceLost() {
    log::warn("Dispositivo D3D11 perdido; recriando");
    if (studio_ != nullptr) {
      studio_->setGraphics(nullptr);  // decodificadores e cache de quadros
    }
    ImGui_ImplDX11_Shutdown();
    swap_.reset();
    gfx_.reset();
    swapReady_ = false;
    if (!gfx_.create() || !swap_.create(gfx_, hwnd_) ||
        !ImGui_ImplDX11_Init(gfx_.device(), gfx_.context())) {
      log::error("Não foi possível recriar o dispositivo D3D11");
      MessageBoxW(hwnd_, L"O dispositivo gráfico foi perdido e não pôde ser recriado.", L"NAAR",
                  MB_ICONERROR);
      PostQuitMessage(2);
      return;
    }
    swapReady_ = true;
    perf_.gpuName = gfx_.adapterName();
    if (studio_ != nullptr) {
      studio_->setGraphics(&gfx_);
    }
    requestFrames(kFramesPerEvent);
  }

  void recordFrameTime(double ms) {
    frameTimes_[frameTimeNext_] = ms;
    frameTimeNext_ = (frameTimeNext_ + 1) % frameTimes_.size();
    frameTimeCount_ = std::min(frameTimeCount_ + 1, frameTimes_.size());
    perf_.frameCpuMsLast = ms;
  }

  void onFirstFrame() {
    firstFrameDone_ = true;
    const double startupMs =
        static_cast<double>(systemTimeNow100ns() - processCreationTime100ns()) / 10000.0;
    log::info("Primeiro quadro desenhado em {:.1f} ms", startupMs);
    if (options_.measureStartup) {
      const ProcessSample s = sampleProcess();
      writeMeasurement(options_.measureOut,
                       {{"window_shown_ms", windowShownMs_},
                        {"startup_ms", startupMs},
                        {"working_set_mb", toMiB(s.workingSetBytes)},
                        {"private_mb", toMiB(s.privateBytes)},
                        {"warp", gfx_.isWarp() ? 1.0 : 0.0}},
                       {{"gpu", gfx_.adapterName()}});
      PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    }
  }

  void updatePerfTimer() {
    const bool visible = app_.perfPanelVisible();
    if (visible && !perfTimerActive_) {
      SetTimer(hwnd_, kPerfTimer, kPerfIntervalMs, nullptr);
      perfTimerActive_ = true;
      havePerfSample_ = false;
      samplePerf();
      requestFrames(1);
    } else if (!visible && perfTimerActive_) {
      KillTimer(hwnd_, kPerfTimer);
      perfTimerActive_ = false;
    }
  }

  void samplePerf() {
    const ProcessSample s = sampleProcess();
    if (havePerfSample_) {
      const CpuUsage cpu = cpuUsageBetween(lastPerfSample_, s);
      perf_.cpuValid = true;
      perf_.cpuPercentOfMachine = cpu.percentOfMachine;
      perf_.cpuPercentOfOneCore = cpu.percentOfOneCore;
    } else {
      perf_.cpuValid = false;
    }
    lastPerfSample_ = s;
    havePerfSample_ = true;
    perf_.workingSetBytes = s.workingSetBytes;
    perf_.privateBytes = s.privateBytes;
    const GraphicsDevice::VideoMemory vm = gfx_.queryVideoMemory();
    perf_.vramUsageBytes = vm.usageBytes;
    perf_.vramBudgetBytes = vm.budgetBytes;
    perf_.logDropped = log::droppedCount();
    if (studio_ != nullptr) {
      const ui::AudioPerf a = studio_->audioPerf();
      perf_.audioRunning = a.running;
      perf_.audioDevice = a.device;
      perf_.audioMode = a.mode;
      perf_.audioSampleFormat = a.sampleFormat;
      perf_.audioSampleRate = a.sampleRate;
      perf_.audioPeriodFrames = a.periodFrames;
      perf_.audioLatencyMs = a.latencyMs;
      perf_.audioLoadPercent = a.loadPercent;
      perf_.audioMaxLoadPercent = a.maxLoadPercent;
      perf_.audioCallbacks = a.callbacks;
      perf_.audioUnderruns = a.underruns;
      perf_.audioOverloads = a.overloads;
    }

    std::vector<double> times(frameTimes_.begin(),
                              frameTimes_.begin() + static_cast<std::ptrdiff_t>(frameTimeCount_));
    if (!times.empty()) {
      const auto mid = times.begin() + static_cast<std::ptrdiff_t>(times.size() / 2);
      std::nth_element(times.begin(), mid, times.end());
      perf_.frameCpuMsP50 = *mid;
      perf_.frameCpuMsMax = *std::max_element(times.begin(), times.end());
    }
  }

  void startIdleMeasurement() {
    idleStarted_ = true;
    idleStart_ = sampleProcess();
    idleStartFrames_ = framesDrawn_;
    idleStartWakeups_ = wakeups_;
    log::info("Medindo CPU parado por {} s", options_.measureIdleSeconds);
    SetTimer(hwnd_, kIdleTimer, static_cast<UINT>(options_.measureIdleSeconds) * 1000u, nullptr);
  }

  void finishIdleMeasurement() {
    const ProcessSample end = sampleProcess();
    const CpuUsage cpu = cpuUsageBetween(idleStart_, end);
    const double seconds = static_cast<double>(end.wallTime100ns - idleStart_.wallTime100ns) / 1e7;
    log::info("CPU parado: {:.4f}% da máquina, {:.3f}% de um núcleo", cpu.percentOfMachine,
              cpu.percentOfOneCore);
    writeMeasurement(options_.measureOut,
                     {{"idle_seconds", seconds},
                      {"idle_cpu_percent_machine", cpu.percentOfMachine},
                      {"idle_cpu_percent_one_core", cpu.percentOfOneCore},
                      {"idle_frames_drawn", static_cast<double>(framesDrawn_ - idleStartFrames_)},
                      {"idle_ui_wakeups", static_cast<double>(wakeups_ - idleStartWakeups_)},
                      {"logical_processors", static_cast<double>(logicalProcessorCount())},
                      {"working_set_mb", toMiB(end.workingSetBytes)},
                      {"private_mb", toMiB(end.privateBytes)}},
                     {{"gpu", gfx_.adapterName()}});
    PostMessageW(hwnd_, WM_CLOSE, 0, 0);
  }

  void shutdown() {
    if (deviceThread_.joinable()) {
      deviceThread_.join();
    }
    if (studio_ != nullptr) {
      studio_->shutdown();
      studio_.reset();
    }
    if (studioTimerMs_ != 0 && hwnd_ != nullptr) {
      KillTimer(hwnd_, kStudioTimer);
      studioTimerMs_ = 0;
    }
    if (perfTimerActive_ && hwnd_ != nullptr) {
      KillTimer(hwnd_, kPerfTimer);
    }
    if (imguiBackendsReady_) {
      ImGui_ImplDX11_Shutdown();
      ImGui_ImplWin32_Shutdown();
      imguiBackendsReady_ = false;
    }
    if (ImGui::GetCurrentContext() != nullptr) {
      ImGui::DestroyContext();
    }
    imguiReady_ = false;
    swapReady_ = false;
    swap_.reset();
    gfx_.reset();
    if (hwnd_ != nullptr && IsWindow(hwnd_)) {
      DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
  }

  MainWindowOptions options_;
  HWND hwnd_ = nullptr;
  GraphicsDevice gfx_;
  SwapChain swap_;
  ui::App app_;
  std::unique_ptr<ui::Studio> studio_;
  unsigned studioTimerMs_ = 0;
  std::wstring title_;
  ui::PerfStats perf_;
  std::string iniPath_;

  std::thread deviceThread_;
  double windowShownMs_ = 0.0;
  int framesPending_ = 0;  // o primeiro pedido vem quando o D3D11 fica pronto
  bool minimized_ = false;
  bool inSizeMove_ = false;
  bool swapReady_ = false;
  bool imguiBackendsReady_ = false;
  bool imguiReady_ = false;
  bool firstFrameDone_ = false;
  bool perfTimerActive_ = false;
  bool havePerfSample_ = false;
  ProcessSample lastPerfSample_;

  std::array<double, 240> frameTimes_{};
  std::size_t frameTimeCount_ = 0;
  std::size_t frameTimeNext_ = 0;
  std::uint64_t framesDrawn_ = 0;
  std::uint64_t wakeups_ = 0;

  bool idleStarted_ = false;
  ProcessSample idleStart_;
  std::uint64_t idleStartFrames_ = 0;
  std::uint64_t idleStartWakeups_ = 0;
};

}  // namespace

int runMainWindow(HINSTANCE instance, const MainWindowOptions& options) {
  MainWindow window(options);
  return window.run(instance);
}

}  // namespace naar::platform
