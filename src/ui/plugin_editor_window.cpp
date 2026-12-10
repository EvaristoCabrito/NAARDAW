#include "ui/plugin_editor_window.h"

#include <dwmapi.h>

#include "core/log.h"

namespace naar::ui {

namespace {

constexpr wchar_t kClass[] = L"NaarPluginEditor";

std::wstring widen(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n > 0 ? n - 1 : 0), L'\0');
  if (n > 1) {
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
  }
  return w;
}

bool registerClass(HINSTANCE instance, WNDPROC proc) {
  static bool done = false;
  if (done) {
    return true;
  }
  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = proc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wc.hbrBackground = CreateSolidBrush(RGB(20, 20, 23));
  wc.lpszClassName = kClass;
  done = RegisterClassExW(&wc) != 0;
  return done;
}

}  // namespace

DWORD PluginEditorWindow::style() const {
  DWORD s = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
  if (resizable_) {
    s |= WS_THICKFRAME | WS_MAXIMIZEBOX;
  }
  return s;
}

bool PluginEditorWindow::open(HWND owner, plugins::IPluginInstance* plugin,
                              const std::string& title, std::function<void()> onClosed) {
  close();
  if (plugin == nullptr || !plugin->hasEditor()) {
    return false;
  }
  HINSTANCE instance = GetModuleHandleW(nullptr);
  if (!registerClass(instance, &PluginEditorWindow::wndProcThunk)) {
    return false;
  }
  plugin_ = plugin;
  onClosed_ = std::move(onClosed);
  resizable_ = false;
  // Criada invisível; o tamanho certo só se sabe depois de o editor abrir.
  hwnd_ = CreateWindowExW(0, kClass, widen(title).c_str(), style(), CW_USEDEFAULT, CW_USEDEFAULT,
                          400, 300, owner, nullptr, instance, this);
  if (hwnd_ == nullptr) {
    plugin_ = nullptr;
    return false;
  }
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

  const float scale = static_cast<float>(GetDpiForWindow(hwnd_)) / USER_DEFAULT_SCREEN_DPI;
  if (!plugin->openEditor(hwnd_, scale)) {
    log::error("O editor de \"{}\" não abriu", plugin->description().name);
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    plugin_ = nullptr;
    return false;
  }
  resizable_ = plugin->editorResizable();
  SetWindowLongPtrW(hwnd_, GWL_STYLE, static_cast<LONG_PTR>(style()));
  const plugins::EditorSize size = plugin->editorSize();
  setClientSize(size.width > 0 ? size.width : 400, size.height > 0 ? size.height : 300);
  ShowWindow(hwnd_, SW_SHOWNORMAL);
  return true;
}

void PluginEditorWindow::close() {
  if (hwnd_ == nullptr) {
    return;
  }
  if (plugin_ != nullptr) {
    plugin_->closeEditor();  // o editor sai antes de a janela pai sumir
  }
  HWND h = hwnd_;
  hwnd_ = nullptr;
  plugin_ = nullptr;
  DestroyWindow(h);
}

void PluginEditorWindow::setClientSize(int width, int height) {
  const UINT dpi = GetDpiForWindow(hwnd_);
  RECT rc{0, 0, width, height};
  AdjustWindowRectExForDpi(&rc, style(), FALSE, 0, dpi);
  settingSize_ = true;
  SetWindowPos(hwnd_, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  settingSize_ = false;
}

void PluginEditorWindow::resizeToEditor(plugins::EditorSize size) {
  if (hwnd_ != nullptr && size.width > 0 && size.height > 0) {
    setClientSize(size.width, size.height);
  }
}

LRESULT CALLBACK PluginEditorWindow::wndProcThunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_NCCREATE) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
  }
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto* self = reinterpret_cast<PluginEditorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  return self != nullptr ? self->wndProc(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PluginEditorWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SIZING: {
      if (!resizable_ || plugin_ == nullptr) {
        break;
      }
      // Ajusta o retângulo arrastado aos limites do editor.
      auto* r = reinterpret_cast<RECT*>(lp);  // NOLINT(performance-no-int-to-ptr)
      RECT frame{0, 0, 0, 0};
      AdjustWindowRectExForDpi(&frame, style(), FALSE, 0, GetDpiForWindow(hwnd));
      const int extraW = (frame.right - frame.left);
      const int extraH = (frame.bottom - frame.top);
      const plugins::EditorSize want = plugin_->constrainEditorSize(
          {(r->right - r->left) - extraW, (r->bottom - r->top) - extraH});
      if (wp == WMSZ_LEFT || wp == WMSZ_TOPLEFT || wp == WMSZ_BOTTOMLEFT) {
        r->left = r->right - want.width - extraW;
      } else {
        r->right = r->left + want.width + extraW;
      }
      if (wp == WMSZ_TOP || wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT) {
        r->top = r->bottom - want.height - extraH;
      } else {
        r->bottom = r->top + want.height + extraH;
      }
      return TRUE;
    }
    case WM_SIZE:
      if (plugin_ != nullptr && !settingSize_ && wp != SIZE_MINIMIZED) {
        plugin_->setEditorSize({LOWORD(lp), HIWORD(lp)});
      }
      return 0;
    case WM_DPICHANGED:
      if (plugin_ != nullptr) {
        // O editor pede o tamanho novo por resizeView, se quiser.
        plugin_->setEditorScale(static_cast<float>(HIWORD(wp)) / USER_DEFAULT_SCREEN_DPI);
        const auto* r = reinterpret_cast<const RECT*>(lp);  // NOLINT(performance-no-int-to-ptr)
        SetWindowPos(hwnd, nullptr, r->left, r->top, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    case WM_CLOSE: {
      auto callback = onClosed_;
      close();
      if (callback) {
        callback();
      }
      return 0;
    }
    default:
      break;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace naar::ui
