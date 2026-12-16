#pragma once
#include <winsock2.h>
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <string>
#include <vector>
#include <cmath>

#include "sensors.h"
#include "cooler.h"
#include "system.h"

class App
{
public:
    App();
    ~App();

    bool Init(HINSTANCE instance, bool startMinimized);
    int Run();

private:
    struct Snapshot
    {
        bool hasTemp = false;
        int temp = 0;
        bool lastSentOk = false;
        bool deviceConnected = false;
        bool running = false;
        bool hasUpdate = false;
        SYSTEMTIME lastUpdate{};
        std::wstring sensor;
        std::wstring source;
        std::wstring message;
    };

    struct Smooth
    {
        double value = 0.0;
        double target = 0.0;
        bool init = false;

        void Set(double t, bool snap)
        {
            if (!init || snap)
            {
                value = target = t;
                init = true;
            }
            else
            {
                target = t;
            }
        }

        bool Step(double dt, double tau, double eps)
        {
            if (!init) return false;
            double diff = target - value;
            if (std::abs(diff) <= eps)
            {
                value = target;
                return false;
            }
            value += diff * (1.0 - std::exp(-dt / tau));
            if (std::abs(target - value) <= eps) value = target;
            return true;
        }
    };

    struct TextFade
    {
        std::wstring oldText;
        std::wstring current;
        float fade = 1.0f;

        void Set(const std::wstring& text, bool instant);
        bool Step(double dt);
    };

    static constexpr UINT WM_APP_STATUS = WM_APP + 1;
    static constexpr UINT WM_APP_SHOW = WM_APP + 2;
    static constexpr UINT WM_APP_TRAY = WM_APP + 3;
    static constexpr UINT_PTR TIMER_ANIM = 1;
    static constexpr UINT_PTR TIMER_TRIM = 2;
    static constexpr UINT MENU_OPEN = 11;
    static constexpr UINT MENU_CLOSE = 12;

    // Window plumbing
    static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK BackWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static DWORD WINAPI MonitorThreadProc(LPVOID param);
    LRESULT MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool CreateWindows();
    bool CreateRendering();
    void DestroyRendering();
    void CreateFonts();
    void DestroyFonts();
    void ApplyBackdrop();
    void EnsureBackplateBelow();
    void PositionWindows(int x, int y);

    // Tray
    void AddTrayIcon();
    void RemoveTrayIcon();
    void UpdateTrayTip(bool hasTemp, int temp);
    void ShowTrayMenu();

    // Monitor worker
    void MonitorLoop();

    // Visibility
    void ShowFromTray();
    void HideToTray();
    void FinishHide();
    void ExitApplication();
    void OnSnapshot();
    void ApplySnapshot(const Snapshot& s, bool animate);

    // Animation / rendering
    float S(float value) const { return value * _scale; }
    bool IsVisibleWindow() const { return !_hidden && !_hiding; }
    void EnsureAnimator();
    void OnAnimTick();
    void Render();
    void DrawContent(Gdiplus::Graphics& g);
    void TrimWorkingSet();

    // Text helpers
    struct TextBox
    {
        float x = 0, y = 0, w = 0, h = 0;
    };
    TextBox Measure(Gdiplus::Graphics& g, const std::wstring& text, Gdiplus::Font* font);
    void DrawTextOrigin(Gdiplus::Graphics& g, const std::wstring& text, Gdiplus::Font* font,
                        float originX, float originY, Gdiplus::Color color);
    void DrawTextLeft(Gdiplus::Graphics& g, const std::wstring& text, Gdiplus::Font* font,
                      float left, float top, Gdiplus::Color color);
    void DrawTextRight(Gdiplus::Graphics& g, const std::wstring& text, Gdiplus::Font* font,
                       float right, float top, Gdiplus::Color color);
    void DrawTextCenter(Gdiplus::Graphics& g, const std::wstring& text, Gdiplus::Font* font,
                        float centerX, float top, Gdiplus::Color color);
    void DrawFadeLeft(Gdiplus::Graphics& g, const TextFade& fadeText, Gdiplus::Font* font,
                      float left, float top, Gdiplus::Color color);
    void DrawFadeRight(Gdiplus::Graphics& g, const TextFade& fadeText, Gdiplus::Font* font,
                       float right, float top, Gdiplus::Color color);
    void DrawFadeCenter(Gdiplus::Graphics& g, const TextFade& fadeText, Gdiplus::Font* font,
                        float centerX, float top, Gdiplus::Color color);
    Gdiplus::Color Col(int alpha, int r, int g, int b) const;
    static Gdiplus::Color WithAlpha(Gdiplus::Color c, float factor);
    static Gdiplus::Color TempColor(double temp);
    static Gdiplus::Color LerpColor(Gdiplus::Color a, Gdiplus::Color b, double t);
    static void AddRoundRect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius);
    static std::wstring FormatSource(const std::wstring& source);
    void UpdateAutostartState();

    // Input
    bool HitToggle(int x, int y) const;
    bool HitClose(int x, int y) const;
    void OnToggleClicked();
    void UpdateCursor();

    HINSTANCE _instance = nullptr;
    HWND _main = nullptr;
    HWND _back = nullptr;
    HICON _icon = nullptr;
    UINT _taskbarCreatedMsg = 0;
    NOTIFYICONDATAW _nid{};
    bool _trayAdded = false;
    std::wstring _trayTip;

    int _W = 340;
    int _H = 520;
    float _scale = 1.0f;
    int _winX = 0;
    int _winY = 0;
    int _radiusPx = 28;
    bool _startMinimized = false;
    bool _hidden = false;
    bool _hiding = false;
    bool _exiting = false;
    bool _quitPosted = false;

    // GDI+ resources
    ULONG_PTR _gdiplusToken = 0;
    HDC _memDC = nullptr;
    HBITMAP _dib = nullptr;
    void* _dibBits = nullptr;
    Gdiplus::Bitmap* _bmp = nullptr;
    Gdiplus::Graphics* _measureGraphics = nullptr;
    Gdiplus::FontFamily* _famRegular = nullptr;
    Gdiplus::FontFamily* _famSemiBold = nullptr;
    Gdiplus::Font* _fTitle = nullptr;
    Gdiplus::Font* _fCpu = nullptr;
    Gdiplus::Font* _fCaption = nullptr;
    Gdiplus::Font* _fTemp = nullptr;
    Gdiplus::Font* _fUnit = nullptr;
    Gdiplus::Font* _fStatus = nullptr;
    Gdiplus::Font* _fLabel = nullptr;
    Gdiplus::Font* _fValue = nullptr;
    Gdiplus::Font* _fToggle = nullptr;
    Gdiplus::Font* _fToggleSub = nullptr;
    Gdiplus::StringFormat* _fmt = nullptr;
    std::wstring _cpuName;
    std::wstring _cpuDisplay;

    // Monitor
    CRITICAL_SECTION _cs{};
    bool _csInit = false;
    Snapshot _snap;
    HANDLE _stopEvent = nullptr;
    HANDLE _workerThread = nullptr;
    SensorReader _sensors;
    Cooler _cooler;

    // IPC
    IpcServer _ipcServer;
    bool _ipcStarted = false;

    // UI state
    bool _hasTemp = false;
    bool _hasRange = false;
    int _minTemp = 0;
    int _maxTemp = 0;
    bool _autostart = false;
    bool _firstSnapshot = true;
    bool _firstToggle = true;
    double _statusTargetW = 0.0;
    std::wstring _lastStatusTarget;

    // Animation state
    bool _animating = false;
    bool _trimmedVisible = false;
    double _lastTick = 0.0;
    Smooth _sTemp;
    Smooth _sDim;
    Smooth _sKnob;
    Smooth _sPillW;
    Smooth _sShowA;
    Smooth _sShowOff;
    Smooth _dotR;
    Smooth _dotG;
    Smooth _dotB;
    TextFade _tStatus;
    TextFade _tSensor;
    TextFade _tSource;
    TextFade _tCooler;
    TextFade _tUpdated;
    TextFade _tRange;

    // Input state
    bool _dragging = false;
    bool _dragMoved = false;
    bool _mouseOnToggle = false;
    bool _mouseOnToggleDown = false;
    bool _mouseOnCloseDown = false;
    bool _toggleHover = false;
    bool _closeHover = false;
    bool _trackingLeave = false;
    POINT _dragStartCursor{};
    int _dragStartWinX = 0;
    int _dragStartWinY = 0;
    POINT _lastMouseClient{};
};
