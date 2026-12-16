#include <cmath>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "app.h"
#include <dwmapi.h>

using namespace Gdiplus;

namespace
{
App* g_app = nullptr;

const wchar_t kMainClass[] = L"LowSirenMainWnd";
const wchar_t kBackClass[] = L"LowSirenBackWnd";

// Tint for the acrylic backplate (ABGR): dark blue-black, mostly opaque.
constexpr DWORD kAccentGradient = 0xC8140E0B;

enum AccentState
{
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4
};

struct ACCENT_POLICY
{
    DWORD AccentState;
    DWORD AccentFlags;
    DWORD GradientColor;
    DWORD AnimationId;
};

enum WINDOWCOMPOSITIONATTRIB
{
    WCA_ACCENT_POLICY = 19
};

struct WINDOWCOMPOSITIONATTRIBDATA
{
    WINDOWCOMPOSITIONATTRIB Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

typedef BOOL(WINAPI* SetWindowCompositionAttributeFn)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);

double NowSeconds()
{
    static LARGE_INTEGER frequency{};
    if (frequency.QuadPart == 0) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
}

int ClampByte(double v)
{
    if (v < 0.0) return 0;
    if (v > 255.0) return 255;
    return (int)std::lround(v);
}

std::wstring FormatClock(const SYSTEMTIME& st)
{
    wchar_t buffer[32];
    swprintf(buffer, 32, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return buffer;
}

std::wstring FormatTemp(int temp)
{
    return std::to_wstring(temp) + L" °C";
}
} // namespace

App::App() = default;

App::~App()
{
    DebugLog(L"~App: begin");
    if (_workerThread)
    {
        if (_stopEvent) SetEvent(_stopEvent);
        WaitForSingleObject(_workerThread, 4000);
        CloseHandle(_workerThread);
        _workerThread = nullptr;
    }
    RemoveTrayIcon();
    if (_ipcStarted)
    {
        _ipcServer.Stop();
        _ipcStarted = false;
    }
    if (_main)
    {
        DestroyWindow(_main);
        _main = nullptr;
    }
    if (_back)
    {
        DestroyWindow(_back);
        _back = nullptr;
    }
    if (_stopEvent)
    {
        CloseHandle(_stopEvent);
        _stopEvent = nullptr;
    }
    DestroyRendering();
    if (_icon)
    {
        DestroyIcon(_icon);
        _icon = nullptr;
    }
    if (_gdiplusToken)
    {
        GdiplusShutdown(_gdiplusToken);
        _gdiplusToken = 0;
    }
    if (_csInit)
    {
        DeleteCriticalSection(&_cs);
        _csInit = false;
    }
    if (g_app == this) g_app = nullptr;
}

void App::TextFade::Set(const std::wstring& text, bool instant)
{
    if (text == current) return;
    if (instant || current.empty())
    {
        current = text;
        oldText.clear();
        fade = 1.0f;
    }
    else
    {
        oldText = current;
        current = text;
        fade = 0.0f;
    }
}

bool App::TextFade::Step(double dt)
{
    if (fade >= 1.0f) return false;
    fade += (float)(dt / 0.16);
    if (fade >= 1.0f)
    {
        fade = 1.0f;
        oldText.clear();
    }
    return true;
}

Color App::Col(int alpha, int r, int g, int b) const
{
    double show = _sShowA.init ? _sShowA.value : 1.0;
    return Color((BYTE)ClampByte(alpha * show), (BYTE)ClampByte(r), (BYTE)ClampByte(g), (BYTE)ClampByte(b));
}

Color App::WithAlpha(Color c, float factor)
{
    return Color((BYTE)ClampByte(c.GetA() * (double)factor), c.GetR(), c.GetG(), c.GetB());
}

Color App::LerpColor(Color a, Color b, double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return Color(
        (BYTE)ClampByte(a.GetA() + (b.GetA() - a.GetA()) * t),
        (BYTE)ClampByte(a.GetR() + (b.GetR() - a.GetR()) * t),
        (BYTE)ClampByte(a.GetG() + (b.GetG() - a.GetG()) * t),
        (BYTE)ClampByte(a.GetB() + (b.GetB() - a.GetB()) * t));
}

Color App::TempColor(double temp)
{
    const Color mint(255, 110, 231, 183);
    const Color warm(255, 242, 211, 138);
    const Color hot(255, 255, 184, 107);
    const Color critical(255, 255, 122, 122);
    if (temp <= 40.0) return mint;
    if (temp <= 65.0) return LerpColor(mint, warm, (temp - 40.0) / 25.0);
    if (temp <= 82.0) return LerpColor(warm, hot, (temp - 65.0) / 17.0);
    if (temp <= 95.0) return LerpColor(hot, critical, (temp - 82.0) / 13.0);
    return critical;
}

std::wstring App::FormatSource(const std::wstring& source)
{
    if (source.empty()) return L"—";
    if (source == L"built-in sensor") return L"встроенный датчик";
    return source;
}

void App::AddRoundRect(GraphicsPath& path, float x, float y, float w, float h, float radius)
{
    float d = radius * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

bool App::CreateRendering()
{
    GdiplusStartupInput input;
    if (GdiplusStartup(&_gdiplusToken, &input, nullptr) != Ok) return false;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = _W;
    bi.bmiHeader.biHeight = -_H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    _memDC = CreateCompatibleDC(nullptr);
    if (!_memDC) return false;
    _dib = CreateDIBSection(_memDC, &bi, DIB_RGB_COLORS, &_dibBits, nullptr, 0);
    if (!_dib || !_dibBits) return false;
    SelectObject(_memDC, _dib);

    _bmp = new Bitmap(_W, _H, _W * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(_dibBits));
    if (!_bmp || _bmp->GetLastStatus() != Ok) return false;
    _measureGraphics = new Graphics(_bmp);
    CreateFonts();
    return true;
}

void App::DestroyRendering()
{
    DestroyFonts();
    delete _measureGraphics;
    _measureGraphics = nullptr;
    delete _bmp;
    _bmp = nullptr;
    if (_memDC)
    {
        DeleteDC(_memDC);
        _memDC = nullptr;
    }
    if (_dib)
    {
        DeleteObject(_dib);
        _dib = nullptr;
    }
    _dibBits = nullptr;
}

void App::CreateFonts()
{
    _famRegular = new FontFamily(L"Segoe UI");
    if (!_famRegular->IsAvailable())
    {
        delete _famRegular;
        _famRegular = new FontFamily(L"Arial");
    }

    bool hasSemi = true;
    _famSemiBold = new FontFamily(L"Segoe UI Semibold");
    if (!_famSemiBold->IsAvailable())
    {
        delete _famSemiBold;
        _famSemiBold = _famRegular->Clone();
        hasSemi = false;
    }

    auto sz = [this](float base) { return std::max(7.0f, base * _scale); };
    FontStyle semiStyle = hasSemi ? FontStyleRegular : FontStyleBold;

    _fTitle = new Font(_famSemiBold, sz(16.5f), semiStyle, UnitPixel);
    _fCpu = new Font(_famRegular, sz(11.0f), FontStyleRegular, UnitPixel);
    _fCaption = new Font(_famSemiBold, sz(9.5f), semiStyle, UnitPixel);
    _fTemp = new Font(_famSemiBold, sz(54.0f), semiStyle, UnitPixel);
    _fUnit = new Font(_famSemiBold, sz(19.0f), semiStyle, UnitPixel);
    _fStatus = new Font(_famRegular, sz(12.0f), FontStyleRegular, UnitPixel);
    _fLabel = new Font(_famRegular, sz(11.8f), FontStyleRegular, UnitPixel);
    _fValue = new Font(_famRegular, sz(11.8f), FontStyleRegular, UnitPixel);
    _fToggle = new Font(_famRegular, sz(13.0f), FontStyleRegular, UnitPixel);
    _fToggleSub = new Font(_famRegular, sz(11.0f), FontStyleRegular, UnitPixel);

    _fmt = StringFormat::GenericTypographic()->Clone();
    _fmt->SetFormatFlags(_fmt->GetFormatFlags() | StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
    _fmt->SetTrimming(StringTrimmingNone);

    // CPU name, trimmed with an ellipsis if it does not fit the header width.
    _cpuDisplay = _cpuName;
    if (_cpuDisplay.empty()) _cpuDisplay = L"CPU";
    float maxWidth = S(252.0f);
    if (Measure(*_measureGraphics, _cpuDisplay, _fCpu).w > maxWidth)
    {
        while (_cpuDisplay.size() > 1 &&
               Measure(*_measureGraphics, _cpuDisplay + L"…", _fCpu).w > maxWidth)
            _cpuDisplay.pop_back();
        _cpuDisplay += L"…";
    }
}

void App::DestroyFonts()
{
    auto delFont = [](Font*& f) { delete f; f = nullptr; };
    delFont(_fTitle);
    delFont(_fCpu);
    delFont(_fCaption);
    delFont(_fTemp);
    delFont(_fUnit);
    delFont(_fStatus);
    delFont(_fLabel);
    delFont(_fValue);
    delFont(_fToggle);
    delFont(_fToggleSub);
    if (_fmt) { delete _fmt; _fmt = nullptr; }
    if (_famSemiBold) { delete _famSemiBold; _famSemiBold = nullptr; }
    if (_famRegular) { delete _famRegular; _famRegular = nullptr; }
}

App::TextBox App::Measure(Graphics& g, const std::wstring& text, Font* font)
{
    RectF box;
    g.MeasureString(text.c_str(), (int)text.size(), font, PointF(0, 0), _fmt, &box);
    return {box.X, box.Y, box.Width, box.Height};
}

void App::DrawTextOrigin(Graphics& g, const std::wstring& text, Font* font, float originX, float originY, Color color)
{
    if (text.empty()) return;
    SolidBrush brush(color);
    g.DrawString(text.c_str(), (int)text.size(), font, PointF(originX, originY), _fmt, &brush);
}

void App::DrawTextLeft(Graphics& g, const std::wstring& text, Font* font, float left, float top, Color color)
{
    TextBox m = Measure(g, text, font);
    DrawTextOrigin(g, text, font, left - m.x, top - m.y, color);
}

void App::DrawTextRight(Graphics& g, const std::wstring& text, Font* font, float right, float top, Color color)
{
    TextBox m = Measure(g, text, font);
    DrawTextOrigin(g, text, font, right - m.w - m.x, top - m.y, color);
}

void App::DrawTextCenter(Graphics& g, const std::wstring& text, Font* font, float centerX, float top, Color color)
{
    TextBox m = Measure(g, text, font);
    DrawTextOrigin(g, text, font, centerX - m.w / 2.0f - m.x, top - m.y, color);
}

void App::DrawFadeLeft(Graphics& g, const TextFade& fadeText, Font* font, float left, float top, Color color)
{
    if (fadeText.fade >= 1.0f)
    {
        DrawTextLeft(g, fadeText.current, font, left, top, color);
        return;
    }
    if (!fadeText.oldText.empty())
        DrawTextLeft(g, fadeText.oldText, font, left, top, WithAlpha(color, 1.0f - fadeText.fade));
    DrawTextLeft(g, fadeText.current, font, left, top, WithAlpha(color, fadeText.fade));
}

void App::DrawFadeRight(Graphics& g, const TextFade& fadeText, Font* font, float right, float top, Color color)
{
    if (fadeText.fade >= 1.0f)
    {
        DrawTextRight(g, fadeText.current, font, right, top, color);
        return;
    }
    if (!fadeText.oldText.empty())
        DrawTextRight(g, fadeText.oldText, font, right, top, WithAlpha(color, 1.0f - fadeText.fade));
    DrawTextRight(g, fadeText.current, font, right, top, WithAlpha(color, fadeText.fade));
}

void App::DrawFadeCenter(Graphics& g, const TextFade& fadeText, Font* font, float centerX, float top, Color color)
{
    if (fadeText.fade >= 1.0f)
    {
        DrawTextCenter(g, fadeText.current, font, centerX, top, color);
        return;
    }
    if (!fadeText.oldText.empty())
        DrawTextCenter(g, fadeText.oldText, font, centerX, top, WithAlpha(color, 1.0f - fadeText.fade));
    DrawTextCenter(g, fadeText.current, font, centerX, top, WithAlpha(color, fadeText.fade));
}

LRESULT CALLBACK App::MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_app) return g_app->MainProc(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK App::BackWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool App::CreateWindows()
{
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = _instance;
    wc.hIcon = _icon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    WNDCLASSEXW wb{};
    wb.cbSize = sizeof(wb);
    wb.style = CS_HREDRAW | CS_VREDRAW;
    wb.lpfnWndProc = BackWndProc;
    wb.hInstance = _instance;
    wb.lpszClassName = kBackClass;
    if (!RegisterClassExW(&wb) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    _taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    _back = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                            kBackClass, L"", WS_POPUP,
                            _winX, _winY, _W, _H, nullptr, nullptr, _instance, nullptr);
    if (!_back) return false;

    _main = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW,
                            kMainClass, L"LowSiren", WS_POPUP,
                            _winX, _winY, _W, _H, nullptr, nullptr, _instance, nullptr);
    if (!_main) return false;

    return true;
}

void App::ApplyBackdrop()
{
    if (!_back) return;

    // Both surfaces get the exact same rounded region: the acrylic backplate must not
    // show a second arc around the content layer.
    SetWindowRgn(_back, CreateRoundRectRgn(0, 0, _W + 1, _H + 1, _radiusPx * 2, _radiusPx * 2), TRUE);
    SetWindowRgn(_main, CreateRoundRectRgn(0, 0, _W + 1, _H + 1, _radiusPx * 2, _radiusPx * 2), TRUE);

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto setAttribute = reinterpret_cast<SetWindowCompositionAttributeFn>(
        GetProcAddress(user32, "SetWindowCompositionAttribute"));
    if (setAttribute)
    {
        ACCENT_POLICY policy{ACCENT_ENABLE_ACRYLICBLURBEHIND, 0, kAccentGradient, 0};
        WINDOWCOMPOSITIONATTRIBDATA data{WCA_ACCENT_POLICY, &policy, sizeof(policy)};
        setAttribute(_back, &data);
    }

    int corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(_back, 33, &corner, sizeof(corner));
    int borderNone = (int)0xFFFFFFFE; // DWMWA_COLOR_NONE
    DwmSetWindowAttribute(_back, 34, &borderNone, sizeof(borderNone));
}

void App::EnsureBackplateBelow()
{
    if (!_main || !_back || _hidden) return;
    SetWindowPos(_back, _main, _winX, _winY, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void App::PositionWindows(int x, int y)
{
    _winX = x;
    _winY = y;
    if (_main)
        SetWindowPos(_main, HWND_TOP, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    if (_back)
        SetWindowPos(_back, _main, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void App::AddTrayIcon()
{
    if (!_main || _trayAdded) return;
    ZeroMemory(&_nid, sizeof(_nid));
    _nid.cbSize = sizeof(_nid);
    _nid.hWnd = _main;
    _nid.uID = 1;
    _nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    _nid.uCallbackMessage = WM_APP_TRAY;
    _nid.hIcon = _icon;
    lstrcpynW(_nid.szTip, _trayTip.empty() ? L"LowSiren" : _trayTip.c_str(), 128);
    _trayAdded = Shell_NotifyIconW(NIM_ADD, &_nid) != FALSE;
}

void App::RemoveTrayIcon()
{
    if (_trayAdded && _main)
    {
        Shell_NotifyIconW(NIM_DELETE, &_nid);
        _trayAdded = false;
    }
}

void App::UpdateTrayTip(bool hasTemp, int temp)
{
    std::wstring tip = hasTemp ? L"LowSiren · " + FormatTemp(temp) : L"LowSiren";
    if (tip == _trayTip) return;
    _trayTip = tip;
    if (!_trayAdded) return;

    NOTIFYICONDATAW data = _nid;
    data.uFlags = NIF_TIP | NIF_SHOWTIP;
    lstrcpynW(data.szTip, _trayTip.c_str(), 128);
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

void App::ShowTrayMenu()
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, MENU_OPEN, L"Открыть LowSiren");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, MENU_CLOSE, L"Закрыть LowSiren");
    SetMenuDefaultItem(menu, MENU_OPEN, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(_main);
    UINT command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, _main, nullptr);
    PostMessageW(_main, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (command == MENU_OPEN)
        ShowFromTray();
    else if (command == MENU_CLOSE)
        ExitApplication();
}

bool App::Init(HINSTANCE instance, bool startMinimized)
{
    DebugLog(L"Init: start minimized=%d", (int)startMinimized);
    g_app = this;
    _instance = instance;
    _startMinimized = startMinimized;
    _hidden = true;

    InitializeCriticalSection(&_cs);
    _csInit = true;

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    UINT dpi = 96;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    typedef UINT(WINAPI * GetDpiForSystemFn)();
    auto getDpi = reinterpret_cast<GetDpiForSystemFn>(GetProcAddress(user32, "GetDpiForSystem"));
    if (getDpi) dpi = getDpi();
    _scale = std::max(1.0f, (float)dpi / 96.0f);
    _W = (int)std::lround(340.0f * _scale);
    _H = (int)std::lround(520.0f * _scale);
    _radiusPx = (int)std::lround(28.0f * _scale);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    _winX = workArea.left + (workArea.right - workArea.left - _W) / 2;
    _winY = workArea.top + (workArea.bottom - workArea.top - _H) / 2;

    _icon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    _cpuName = ReadCpuName();
    DebugLog(L"Init: cpu=%s icon=%p size=%dx%d", _cpuName.c_str(), (void*)_icon, _W, _H);

    if (!CreateRendering()) { DebugLog(L"Init: CreateRendering failed"); return false; }
    if (!CreateWindows()) { DebugLog(L"Init: CreateWindows failed %lu", GetLastError()); return false; }
    DebugLog(L"Init: windows %p %p", (void*)_main, (void*)_back);

    ApplyBackdrop();
    DebugLog(L"Init: backdrop applied");

    _tStatus.current = L"Запуск...";
    _tSensor.current = L"—";
    _tSource.current = L"—";
    _tCooler.current = L"—";
    _tUpdated.current = L"—";
    _tRange.current = L"—";
    _lastStatusTarget = _tStatus.current;
    _sPillW.Set(S(24.0f) + S(8.0f) + S(8.0f) + Measure(*_measureGraphics, _tStatus.current, _fStatus).w, true);

    _sShowA.Set(_startMinimized ? 0.0 : 1.0, true);
    _sShowOff.Set(_startMinimized ? S(10.0f) : 0.0, true);
    _sDim.Set(1.0, true);
    _sKnob.Set(0.0, true);
    _dotR.Set(138.0 / 255.0, true);
    _dotG.Set(147.0 / 255.0, true);
    _dotB.Set(163.0 / 255.0, true);

    UpdateAutostartState();
    DebugLog(L"Init: autostart=%d", (int)_autostart);

    AddTrayIcon();
    DebugLog(L"Init: tray=%d", (int)_trayAdded);
    _ipcStarted = _ipcServer.Start(_main, WM_APP_SHOW);
    DebugLog(L"Init: ipc=%d", (int)_ipcStarted);

    _stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    _workerThread = CreateThread(nullptr, 0, MonitorThreadProc, this, 0, nullptr);
    DebugLog(L"Init: worker=%p", (void*)_workerThread);

    _lastTick = NowSeconds();

    if (!_startMinimized)
        ShowFromTray();
    else
        SetTimer(_main, TIMER_TRIM, 1200, nullptr);
    DebugLog(L"Init: done");

    return true;
}

int App::Run()
{
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}

void App::UpdateAutostartState()
{
    _autostart = TaskIsInstalled();
    _sKnob.Set(_autostart ? 1.0 : 0.0, true);
    _firstToggle = false;
}

DWORD WINAPI App::MonitorThreadProc(LPVOID param)
{
    reinterpret_cast<App*>(param)->MonitorLoop();
    return 0;
}

void App::MonitorLoop()
{
    bool elevated = IsElevated();
    while (true)
    {
        Snapshot snapshot;
        std::wstring error;
        TempReading reading = _sensors.Read(elevated, &error);
        if (reading.ok)
        {
            bool sent = _cooler.Send(reading.degrees);
            snapshot.hasTemp = true;
            snapshot.temp = reading.degrees;
            snapshot.sensor = reading.label;
            snapshot.source = reading.source;
            snapshot.lastSentOk = sent;
            snapshot.deviceConnected = sent;
            snapshot.message = sent ? L"Sent temperature" : L"Cooler write failed";
        }
        else
        {
            snapshot.hasTemp = false;
            snapshot.lastSentOk = false;
            snapshot.deviceConnected = false;
            snapshot.message = error;
        }
        snapshot.running = true;
        snapshot.hasUpdate = true;
        GetLocalTime(&snapshot.lastUpdate);

        EnterCriticalSection(&_cs);
        _snap = snapshot;
        LeaveCriticalSection(&_cs);
        if (_main) PostMessageW(_main, WM_APP_STATUS, 0, 0);

        DWORD wait = WaitForSingleObject(_stopEvent, 1000);
        if (wait == WAIT_OBJECT_0) break;
    }

    _cooler.TurnOffDisplay();
    _cooler.Close();
    _sensors.Close();
}

void App::ShowFromTray()
{
    DebugLog(L"ShowFromTray: hidden=%d hiding=%d main=%p", (int)_hidden, (int)_hiding, (void*)_main);
    if (_exiting || !_main) return;
    if (!_hidden && !_hiding)
    {
        EnsureBackplateBelow();
        SetForegroundWindow(_main);
        return;
    }

    KillTimer(_main, TIMER_TRIM);
    _hiding = false;
    _hidden = false;

    _sShowA.init = true;
    _sShowA.value = 0.0;
    _sShowA.target = 1.0;
    _sShowOff.init = true;
    _sShowOff.value = S(10.0f);
    _sShowOff.target = 0.0;

    ShowWindow(_back, SW_SHOWNOACTIVATE);
    Render();
    ShowWindow(_main, SW_SHOW);
    EnsureBackplateBelow();
    SetForegroundWindow(_main);
    EnsureAnimator();
    RECT rc{};
    GetWindowRect(_main, &rc);
    DebugLog(L"ShowFromTray: shown rect=%ld,%ld,%ld,%ld visible=%d", rc.left, rc.top, rc.right, rc.bottom,
             (int)IsWindowVisible(_main));
}

void App::HideToTray()
{
    if (_hidden || _hiding || _exiting) return;

    if (_dragging)
    {
        _dragging = false;
        _dragMoved = false;
        if (GetCapture() == _main) ReleaseCapture();
    }
    _mouseOnToggleDown = false;
    _hiding = true;
    _sShowA.target = 0.0;
    _sShowOff.target = S(-6.0f);
    EnsureAnimator();
}

void App::FinishHide()
{
    if (_main) ShowWindow(_main, SW_HIDE);
    if (_back) ShowWindow(_back, SW_HIDE);
    _hidden = true;
    _hiding = false;
    if (_main) SetTimer(_main, TIMER_TRIM, 2000, nullptr);
}

void App::ExitApplication()
{
    DebugLog(L"ExitApplication: requested");
    if (_exiting) return;
    _exiting = true;
    if (_main)
    {
        KillTimer(_main, TIMER_ANIM);
        KillTimer(_main, TIMER_TRIM);
    }
    _animating = false;

    if (_workerThread)
    {
        if (_stopEvent) SetEvent(_stopEvent);
        WaitForSingleObject(_workerThread, 4000);
        CloseHandle(_workerThread);
        _workerThread = nullptr;
    }
    RemoveTrayIcon();
    if (_ipcStarted)
    {
        _ipcServer.Stop();
        _ipcStarted = false;
    }
    if (_main)
    {
        DestroyWindow(_main);
        _main = nullptr;
    }
    if (_back)
    {
        DestroyWindow(_back);
        _back = nullptr;
    }
}

void App::OnSnapshot()
{
    Snapshot snapshot;
    EnterCriticalSection(&_cs);
    snapshot = _snap;
    LeaveCriticalSection(&_cs);

    bool animate = !_hidden && !_hiding;
    ApplySnapshot(snapshot, animate);
    if (!_hidden) Render();
}

void App::ApplySnapshot(const Snapshot& s, bool animate)
{
    bool wasHasTemp = _hasTemp;
    _hasTemp = s.hasTemp;

    if (s.hasTemp)
    {
        if (!_hasRange)
        {
            _minTemp = _maxTemp = s.temp;
            _hasRange = true;
        }
        else
        {
            if (s.temp < _minTemp) _minTemp = s.temp;
            if (s.temp > _maxTemp) _maxTemp = s.temp;
        }
        bool snapTemp = !animate || !_sTemp.init || !wasHasTemp || _firstSnapshot;
        _sTemp.Set(s.temp, snapTemp);
    }

    _sDim.Set(s.lastSentOk ? 1.0 : 0.45, !animate || !_sDim.init);

    std::wstring status;
    Color dotColor;
    if (s.hasTemp && s.lastSentOk)
    {
        status = L"Отправлено на кулер";
        dotColor = Color(255, 110, 231, 183);
    }
    else if (s.hasTemp)
    {
        status = L"Кулер не отвечает";
        dotColor = Color(255, 255, 184, 107);
    }
    else
    {
        status = L"Нет датчика температуры";
        dotColor = Color(255, 138, 147, 163);
    }

    if (status != _lastStatusTarget || !_sPillW.init)
    {
        _lastStatusTarget = status;
        _statusTargetW = S(24.0f) + S(8.0f) + S(8.0f) + Measure(*_measureGraphics, status, _fStatus).w;
    }
    _sPillW.Set(_statusTargetW, !animate || !_sPillW.init);
    _tStatus.Set(status, !animate);

    _dotR.Set(dotColor.GetR() / 255.0, !animate || !_dotR.init);
    _dotG.Set(dotColor.GetG() / 255.0, !animate || !_dotG.init);
    _dotB.Set(dotColor.GetB() / 255.0, !animate || !_dotB.init);

    _tSensor.Set(s.sensor.empty() ? L"—" : s.sensor, !animate);
    _tSource.Set(FormatSource(s.source), !animate);
    _tCooler.Set(!s.hasTemp ? L"—" : (s.lastSentOk ? L"подключён" : L"не найден"), !animate);

    if (s.hasUpdate)
        _tUpdated.Set(FormatClock(s.lastUpdate), !animate);
    else
        _tUpdated.Set(L"—", !animate);

    if (_hasRange)
    {
        wchar_t buffer[48];
        swprintf(buffer, 48, L"%d° / %d°", _minTemp, _maxTemp);
        _tRange.Set(buffer, !animate);
    }
    else
    {
        _tRange.Set(L"—", !animate);
    }

    UpdateTrayTip(s.hasTemp, s.temp);
    _firstSnapshot = false;

    if (animate) EnsureAnimator();
}

void App::TrimWorkingSet()
{
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

void App::EnsureAnimator()
{
    if (!_main) return;
    if (!_animating)
    {
        _animating = true;
        _lastTick = NowSeconds();
        SetTimer(_main, TIMER_ANIM, 16, nullptr);
    }
}

void App::OnAnimTick()
{
    double now = NowSeconds();
    double dt = std::clamp(now - _lastTick, 0.0, 0.05);
    _lastTick = now;

    bool active = false;
    if (_sTemp.Step(dt, 0.20, 0.02)) active = true;
    if (_sDim.Step(dt, 0.18, 0.002)) active = true;
    if (_sKnob.Step(dt, 0.085, 0.004)) active = true;
    if (_sPillW.Step(dt, 0.13, 0.2)) active = true;
    if (_sShowA.Step(dt, 0.09, 0.003)) active = true;
    if (_sShowOff.Step(dt, 0.11, 0.12)) active = true;
    if (_dotR.Step(dt, 0.14, 0.004)) active = true;
    if (_dotG.Step(dt, 0.14, 0.004)) active = true;
    if (_dotB.Step(dt, 0.14, 0.004)) active = true;

    TextFade* texts[] = {&_tStatus, &_tSensor, &_tSource, &_tCooler, &_tUpdated, &_tRange};
    for (TextFade* t : texts)
    {
        if (t->Step(dt)) active = true;
    }

    Render();

    if (!active)
    {
        if (_main) KillTimer(_main, TIMER_ANIM);
        _animating = false;
        if (_hiding)
        {
            FinishHide();
        }
        else if (!_trimmedVisible)
        {
            _trimmedVisible = true;
            TrimWorkingSet();
        }
    }
}

void App::Render()
{
    if (!_main || !_bmp || !_memDC) return;

    {
        Graphics g(_bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.SetCompositingQuality(CompositingQualityHighQuality);
        g.Clear(Color(0, 0, 0, 0));
        DrawContent(g);
    }

    POINT src{0, 0};
    POINT dst{_winX, _winY};
    SIZE size{_W, _H};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    HDC screen = GetDC(nullptr);
    UpdateLayeredWindow(_main, screen, &dst, &size, _memDC, &src, 0, &blend, ULW_ALPHA);
    ReleaseDC(nullptr, screen);
}

void App::DrawContent(Graphics& g)
{
    const float W = (float)_W;
    const float H = (float)_H;
    const float padX = S(22.0f);
    const float cx = W / 2.0f;

    // Flat tint over the whole card. The window region clips it to the same rounded
    // silhouette as the acrylic backplate, so no inner "card in a card" outline appears.
    {
        SolidBrush overlay(Col(14, 5, 7, 11));
        g.FillRectangle(&overlay, 0.0f, 0.0f, W, H);
    }

    g.TranslateTransform(0.0f, (float)_sShowOff.value);

    // Header
    DrawTextLeft(g, L"LowSiren", _fTitle, padX, S(14.0f), Col(255, 242, 245, 250));
    DrawTextLeft(g, _cpuDisplay, _fCpu, padX, S(37.0f), Col(255, 133, 143, 160));
    DrawTextRight(g, L"TEMP", _fCaption, W - padX - S(28.0f), S(19.0f), Col(255, 123, 132, 148));

    // Hide-to-tray control (the window is borderless, so there is no system close box).
    {
        const float closeX = W - padX - S(7.0f);
        const float closeY = S(24.0f);
        if (_closeHover)
        {
            SolidBrush hover(Col(30, 255, 255, 255));
            g.FillEllipse(&hover, closeX - S(13.0f), closeY - S(13.0f), S(26.0f), S(26.0f));
        }
        Pen cross(Col(_closeHover ? 255 : 165, 219, 225, 236), std::max(1.0f, S(1.25f)));
        cross.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        const float arm = S(4.2f);
        g.DrawLine(&cross, closeX - arm, closeY - arm, closeX + arm, closeY + arm);
        g.DrawLine(&cross, closeX - arm, closeY + arm, closeX + arm, closeY - arm);
    }

    // Ring
    const float rcx = cx;
    const float rcy = S(172.0f);
    const float radius = S(80.0f);
    const float thickness = S(10.0f);
    {
        Pen track(Col(44, 255, 255, 255), thickness);
        track.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawEllipse(&track, rcx - radius, rcy - radius, radius * 2.0f, radius * 2.0f);
    }

    const bool hasTemp = _hasTemp && _sTemp.init;
    const Color baseColor = hasTemp ? TempColor(_sTemp.value) : Color(255, 154, 154, 162);
    const double dim = _sDim.init ? _sDim.value : 1.0;
    if (hasTemp)
    {
        double fraction = std::clamp(_sTemp.target / 115.0, 0.02, 1.0);
        float sweep = (float)(fraction * 360.0);
        Color arcColor = Col(ClampByte(255.0 * dim), baseColor.GetR(), baseColor.GetG(), baseColor.GetB());
        Color glowColor = Col(ClampByte(55.0 * dim), baseColor.GetR(), baseColor.GetG(), baseColor.GetB());

        if (sweep >= 359.5f)
        {
            Pen glow(glowColor, thickness * 2.3f);
            glow.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawEllipse(&glow, rcx - radius, rcy - radius, radius * 2.0f, radius * 2.0f);
            Pen arc(arcColor, thickness);
            arc.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawEllipse(&arc, rcx - radius, rcy - radius, radius * 2.0f, radius * 2.0f);
        }
        else
        {
            Pen glow(glowColor, thickness * 2.3f);
            glow.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&glow, rcx - radius, rcy - radius, radius * 2.0f, radius * 2.0f, -90.0f, sweep);
            Pen arc(arcColor, thickness);
            arc.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&arc, rcx - radius, rcy - radius, radius * 2.0f, radius * 2.0f, -90.0f, sweep);
        }
    }

    // Center temperature: show the exact reading that was just sent to the cooler,
    // while the ring keeps its smooth transition.
    {
        std::wstring tempText = hasTemp ? std::to_wstring((int)std::lround(_sTemp.target)) : L"—";
        int textAlpha = hasTemp ? ClampByte(255.0 * (0.55 + 0.45 * dim)) : 255;
        Color textColor = hasTemp
            ? Col(textAlpha, baseColor.GetR(), baseColor.GetG(), baseColor.GetB())
            : Col(255, 154, 154, 162);
        Color unitColor = hasTemp
            ? Col(ClampByte(210.0 * (0.55 + 0.45 * dim)), baseColor.GetR(), baseColor.GetG(), baseColor.GetB())
            : Col(200, 154, 154, 162);

        TextBox mt = Measure(g, tempText, _fTemp);
        TextBox mu = Measure(g, L"°C", _fUnit);
        float gap = S(3.0f);
        float totalWidth = mt.w + gap + mu.w;
        float digitsTop = rcy - S(1.0f) - mt.h / 2.0f;
        float unitTop = digitsTop + (mt.h - mu.h) * 0.58f;
        DrawTextOrigin(g, tempText, _fTemp, rcx - totalWidth / 2.0f - mt.x, digitsTop - mt.y, textColor);
        DrawTextOrigin(g, L"°C", _fUnit, rcx + totalWidth / 2.0f - mu.w - mu.x, unitTop - mu.y, unitColor);
    }

    // Status pill
    {
        float pillCenterY = S(286.0f);
        float pillH = S(28.0f);
        float pillW = (float)_sPillW.value;
        if (pillW > 1.0f)
        {
            GraphicsPath pill;
            AddRoundRect(pill, cx - pillW / 2.0f, pillCenterY - pillH / 2.0f, pillW, pillH, pillH / 2.0f);
            SolidBrush pillBrush(Col(27, 255, 255, 255));
            g.FillPath(&pillBrush, &pill);
        }

        float dotSize = S(8.0f);
        float dotGap = S(8.0f);
        TextBox ms = Measure(g, _tStatus.current, _fStatus);
        float groupWidth = dotSize + dotGap + ms.w;
        float groupLeft = cx - groupWidth / 2.0f;
        Color dotColor = Col(255, ClampByte(_dotR.value * 255.0), ClampByte(_dotG.value * 255.0),
                             ClampByte(_dotB.value * 255.0));
        SolidBrush dotBrush(dotColor);
        g.FillEllipse(&dotBrush, groupLeft, pillCenterY - dotSize / 2.0f, dotSize, dotSize);

        float textTop = pillCenterY - ms.h / 2.0f;
        float textCenterX = cx + (dotSize + dotGap) / 2.0f;
        DrawFadeCenter(g, _tStatus, _fStatus, textCenterX, textTop, Col(255, 220, 226, 235));
    }

    // Info block
    {
        Pen separator(Col(22, 255, 255, 255), 1.0f);
        g.DrawLine(&separator, padX, S(314.0f), W - padX, S(314.0f));

        float top0 = S(326.5f);
        float rowH = S(21.5f);
        float valueRight = W - padX;

        auto drawRow = [&](int index, const wchar_t* label, const TextFade& value, Color color)
        {
            float top = top0 + index * rowH;
            DrawTextLeft(g, label, _fLabel, padX, top, Col(255, 136, 146, 163));
            DrawFadeRight(g, value, _fValue, valueRight, top, color);
        };

        drawRow(0, L"Датчик", _tSensor, Col(255, 231, 236, 244));
        drawRow(1, L"Источник", _tSource, Col(255, 231, 236, 244));

        Color coolerColor = Col(255, 231, 236, 244);
        if (_tCooler.current == L"подключён") coolerColor = Col(255, 150, 225, 195);
        else if (_tCooler.current == L"не найден") coolerColor = Col(255, 255, 184, 107);
        drawRow(2, L"Кулер", _tCooler, coolerColor);

        drawRow(3, L"Обновлено", _tUpdated, Col(255, 231, 236, 244));
        drawRow(4, L"Мин / Макс", _tRange, Col(255, 231, 236, 244));

        g.DrawLine(&separator, padX, S(445.0f), W - padX, S(445.0f));
    }

    // Autostart toggle row
    {
        DrawTextLeft(g, L"Start with Windows", _fToggle, padX, S(462.0f), Col(255, 233, 237, 244));
        DrawTextLeft(g, L"Запуск в трее при входе", _fToggleSub, padX, S(483.0f), Col(255, 126, 136, 152));

        float trackW = S(46.0f);
        float trackH = S(26.0f);
        float trackX = W - padX - trackW;
        float trackY = S(468.0f);
        double knob = _sKnob.init ? std::clamp(_sKnob.value, 0.0, 1.0) : 0.0;

        const Color offColor(51, 255, 255, 255);
        const Color onColor(255, 110, 231, 183);
        Color trackColor = LerpColor(offColor, onColor, knob);
        int hoverBoost = _toggleHover ? 14 : 0;
        Color drawnTrack = Col(std::min(255, (int)trackColor.GetA() + hoverBoost), trackColor.GetR(),
                               trackColor.GetG(), trackColor.GetB());
        GraphicsPath track;
        AddRoundRect(track, trackX, trackY, trackW, trackH, trackH / 2.0f);
        SolidBrush trackBrush(drawnTrack);
        g.FillPath(&trackBrush, &track);

        float knobRadius = trackH / 2.0f - S(3.0f);
        float leftCenter = trackX + trackH / 2.0f;
        float rightCenter = trackX + trackW - trackH / 2.0f;
        float knobCenterX = leftCenter + (rightCenter - leftCenter) * (float)knob;
        float knobCenterY = trackY + trackH / 2.0f;

        SolidBrush knobShadow(Col(55, 0, 0, 0));
        g.FillEllipse(&knobShadow, knobCenterX - knobRadius, knobCenterY - knobRadius + S(1.0f),
                      knobRadius * 2.0f, knobRadius * 2.0f);
        SolidBrush knobBrush(Col(255, 244, 247, 251));
        g.FillEllipse(&knobBrush, knobCenterX - knobRadius, knobCenterY - knobRadius,
                      knobRadius * 2.0f, knobRadius * 2.0f);
    }
}

bool App::HitToggle(int x, int y) const
{
    float trackX = (float)_W - S(22.0f) - S(46.0f) - S(10.0f);
    float trackY = S(468.0f) - S(10.0f);
    float hitW = S(46.0f) + S(20.0f);
    float hitH = S(26.0f) + S(20.0f);
    return x >= trackX && x <= trackX + hitW && y >= trackY && y <= trackY + hitH;
}

bool App::HitClose(int x, int y) const
{
    float closeX = (float)_W - S(22.0f) - S(7.0f);
    float closeY = S(24.0f);
    float radius = S(15.0f);
    return x >= closeX - radius && x <= closeX + radius && y >= closeY - radius && y <= closeY + radius;
}

void App::OnToggleClicked()
{
    bool wanted = !_autostart;
    _autostart = wanted;
    _sKnob.Set(wanted ? 1.0 : 0.0, false);
    if (!_hidden)
    {
        EnsureAnimator();
        Render();
    }

    bool ok = wanted ? TaskInstall() : TaskDelete();
    if (!ok && !IsElevated())
    {
        DWORD code = 1;
        std::wstring helperArgs = wanted ? L"--task-install" : L"--task-remove";
        if (RunElevatedAndWait(helperArgs, 15000, &code) && code == 0)
            ok = (TaskIsInstalled() == wanted);
    }

    if (!ok)
    {
        _autostart = !wanted;
    }
    else
    {
        _autostart = TaskIsInstalled();
    }
    _sKnob.Set(_autostart ? 1.0 : 0.0, false);
    if (!_hidden)
    {
        EnsureAnimator();
        Render();
    }
}

void App::UpdateCursor()
{
    if (!_main) return;
    bool overControl = (_toggleHover || _closeHover) && !_dragging;
    HCURSOR cursor = LoadCursorW(nullptr, overControl ? IDC_HAND : IDC_ARROW);
    SetCursor(cursor);
}

LRESULT App::MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (_taskbarCreatedMsg != 0 && msg == _taskbarCreatedMsg)
    {
        _trayAdded = false;
        AddTrayIcon();
        return 0;
    }

    switch (msg)
    {
    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ACTIVATE:
    {
        LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
        if (LOWORD(wp) != WA_INACTIVE) EnsureBackplateBelow();
        return result;
    }

    case WM_WINDOWPOSCHANGED:
    {
        LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
        if (!_hidden && !_dragging && _back && IsWindowVisible(_main))
        {
            RECT rc{};
            GetWindowRect(_main, &rc);
            _winX = rc.left;
            _winY = rc.top;
            SetWindowPos(_back, _main, _winX, _winY, 0, 0,
                         SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        return result;
    }

    case WM_CLOSE:
        DebugLog(L"MainProc: WM_CLOSE exiting=%d", (int)_exiting);
        if (!_exiting)
        {
            HideToTray();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        if (wp && !_exiting) ExitApplication();
        return 0;

    case WM_DESTROY:
        DebugLog(L"MainProc: WM_DESTROY");
        if (!_quitPosted)
        {
            _quitPosted = true;
            PostQuitMessage(0);
        }
        return 0;

    case WM_TIMER:
        if (wp == TIMER_ANIM)
        {
            OnAnimTick();
        }
        else if (wp == TIMER_TRIM)
        {
            KillTimer(hwnd, TIMER_TRIM);
            if (_hidden) TrimWorkingSet();
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT)
        {
            UpdateCursor();
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE:
    {
        if (!_trackingLeave)
        {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            _trackingLeave = true;
        }

        POINT cursor{};
        GetCursorPos(&cursor);
        int mouseX = (int)(short)LOWORD(lp);
        int mouseY = (int)(short)HIWORD(lp);

        if (_dragging)
        {
            int dx = cursor.x - _dragStartCursor.x;
            int dy = cursor.y - _dragStartCursor.y;
            if (!_dragMoved && (std::abs(dx) > 2 || std::abs(dy) > 2)) _dragMoved = true;
            if (_dragMoved) PositionWindows(_dragStartWinX + dx, _dragStartWinY + dy);
        }
        else
        {
            bool toggleHover = HitToggle(mouseX, mouseY);
            bool closeHover = HitClose(mouseX, mouseY);
            if (toggleHover != _toggleHover || closeHover != _closeHover)
            {
                _toggleHover = toggleHover;
                _closeHover = closeHover;
                if (!_hidden && !_exiting) Render();
            }
            UpdateCursor();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        _trackingLeave = false;
        if (_toggleHover || _closeHover)
        {
            _toggleHover = false;
            _closeHover = false;
            UpdateCursor();
            if (!_hidden && !_exiting) Render();
        }
        return 0;

    case WM_LBUTTONDOWN:
    {
        POINT cursor{};
        GetCursorPos(&cursor);
        int mouseX = (int)(short)LOWORD(lp);
        int mouseY = (int)(short)HIWORD(lp);
        SetCapture(hwnd);
        if (HitToggle(mouseX, mouseY))
        {
            _mouseOnToggleDown = true;
            _mouseOnCloseDown = false;
            _dragging = false;
        }
        else if (HitClose(mouseX, mouseY))
        {
            _mouseOnToggleDown = false;
            _mouseOnCloseDown = true;
            _dragging = false;
        }
        else
        {
            _mouseOnToggleDown = false;
            _mouseOnCloseDown = false;
            _dragging = true;
            _dragMoved = false;
            _dragStartCursor = cursor;
            _dragStartWinX = _winX;
            _dragStartWinY = _winY;
        }
        return 0;
    }

    case WM_LBUTTONUP:
    {
        bool wasOnToggle = _mouseOnToggleDown;
        bool wasOnClose = _mouseOnCloseDown;
        _mouseOnToggleDown = false;
        _mouseOnCloseDown = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        if (_dragging)
        {
            _dragging = false;
            if (_dragMoved)
            {
                _dragMoved = false;
                EnsureBackplateBelow();
            }
            return 0;
        }
        POINT cursor{};
        GetCursorPos(&cursor);
        ScreenToClient(hwnd, &cursor);
        if (wasOnClose)
        {
            if (HitClose(cursor.x, cursor.y)) HideToTray();
            return 0;
        }
        if (wasOnToggle && HitToggle(cursor.x, cursor.y))
            OnToggleClicked();
        return 0;
    }

    case WM_CAPTURECHANGED:
        _dragging = false;
        _dragMoved = false;
        _mouseOnToggleDown = false;
        _mouseOnCloseDown = false;
        return 0;

    case WM_APP_STATUS:
        OnSnapshot();
        return 0;

    case WM_APP_SHOW:
        ShowFromTray();
        return 0;

    case WM_APP_TRAY:
        switch (LOWORD(lp))
        {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            ShowFromTray();
            return 0;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
            ShowTrayMenu();
            return 0;
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}
