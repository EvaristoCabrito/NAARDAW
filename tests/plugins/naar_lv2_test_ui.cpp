// Interface ui:WindowsUI de teste do urn:naar:test:lv2-synth (etapa 9).
// Uma janela filha da que o host passa em ui:parent, 320 × 200:
//   - port_event da porta 3 (nível) vira o texto "level=0.500";
//   - a mensagem WM_APP + 1 (wParam = valor × 1000) manda o nível ao host
//     pela write_function;
//   - cada idle() soma 1 na propriedade "naar-idles" da janela;
//   - ui:resize (extensão) muda o tamanho da janela.

#include <windows.h>

#include <lv2/ui/ui.h>

#include <cstdint>
#include <cwchar>
#include <cstring>

namespace {

constexpr wchar_t kClass[] = L"NaarLv2TestUi";
int gOpen = 0;  // interfaces abertas: a classe sai com a última

struct TestUi {
  HWND hwnd = nullptr;
  LV2UI_Write_Function write = nullptr;
  LV2UI_Controller controller = nullptr;
  intptr_t idles = 0;
};

HINSTANCE self() {
  HINSTANCE instance = nullptr;
  GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      reinterpret_cast<LPCWSTR>(&gOpen), &instance);
  return instance;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  auto* ui = reinterpret_cast<TestUi*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (msg == WM_APP + 1 && ui != nullptr) {
    const float v = static_cast<float>(wp) / 1000.0f;
    ui->write(ui->controller, 3, sizeof(float), 0, &v);
    return 1;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LV2UI_Handle instantiate(const LV2UI_Descriptor*, const char*, const char*,
                         LV2UI_Write_Function write, LV2UI_Controller controller,
                         LV2UI_Widget* widget, const LV2_Feature* const* features) {
  HWND parent = nullptr;
  const LV2UI_Resize* resize = nullptr;
  for (int i = 0; features != nullptr && features[i] != nullptr; ++i) {
    if (std::strcmp(features[i]->URI, LV2_UI__parent) == 0) {
      parent = static_cast<HWND>(features[i]->data);
    } else if (std::strcmp(features[i]->URI, LV2_UI__resize) == 0) {
      resize = static_cast<const LV2UI_Resize*>(features[i]->data);
    }
  }
  if (parent == nullptr) {
    return nullptr;
  }
  if (gOpen++ == 0) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = self();
    wc.lpszClassName = kClass;
    RegisterClassW(&wc);
  }
  auto* ui = new TestUi();
  ui->write = write;
  ui->controller = controller;
  ui->hwnd = CreateWindowExW(0, kClass, L"", WS_CHILD | WS_VISIBLE, 0, 0, 320, 200, parent, nullptr,
                             self(), nullptr);
  SetWindowLongPtrW(ui->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ui));
  if (resize != nullptr) {
    resize->ui_resize(resize->handle, 320, 200);
  }
  *widget = ui->hwnd;
  return ui;
}

void cleanup(LV2UI_Handle handle) {
  auto* ui = static_cast<TestUi*>(handle);
  RemovePropW(ui->hwnd, L"naar-idles");
  DestroyWindow(ui->hwnd);
  delete ui;
  if (--gOpen == 0) {
    UnregisterClassW(kClass, self());
  }
}

void portEvent(LV2UI_Handle handle, uint32_t port, uint32_t size, uint32_t format,
               const void* buffer) {
  auto* ui = static_cast<TestUi*>(handle);
  if (port != 3 || format != 0 || size != sizeof(float)) {
    return;
  }
  float v = 0.0f;
  std::memcpy(&v, buffer, sizeof(float));
  wchar_t text[64] = {};
  std::swprintf(text, 64, L"level=%.3f", static_cast<double>(v));
  SetWindowTextW(ui->hwnd, text);
}

int idle(LV2UI_Handle handle) {
  auto* ui = static_cast<TestUi*>(handle);
  ++ui->idles;
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  SetPropW(ui->hwnd, L"naar-idles", reinterpret_cast<HANDLE>(ui->idles));
  return 0;
}

int uiResize(LV2UI_Feature_Handle handle, int width, int height) {
  auto* ui = static_cast<TestUi*>(handle);
  SetWindowPos(ui->hwnd, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
  return 0;
}

const LV2UI_Idle_Interface kIdle = {idle};
const LV2UI_Resize kResize = {nullptr, uiResize};

const void* extensionData(const char* uri) {
  if (std::strcmp(uri, LV2_UI__idleInterface) == 0) {
    return &kIdle;
  }
  if (std::strcmp(uri, LV2_UI__resize) == 0) {
    return &kResize;
  }
  return nullptr;
}

const LV2UI_Descriptor kDescriptor = {"urn:naar:test:lv2-synth#ui", instantiate, cleanup, portEvent,
                                      extensionData};

}  // namespace

LV2_SYMBOL_EXPORT const LV2UI_Descriptor* lv2ui_descriptor(uint32_t index) {
  return index == 0 ? &kDescriptor : nullptr;
}
