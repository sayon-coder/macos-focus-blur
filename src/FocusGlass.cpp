#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include "GpuCompositor.h"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <stdexcept>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

namespace
{
    namespace wgc = winrt::Windows::Graphics::Capture;
    namespace wdx = winrt::Windows::Graphics::DirectX;
    namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

    constexpr wchar_t kAppClass[] = L"FocusGlass.HiddenHost";
    constexpr wchar_t kOverlayClass[] = L"FocusGlass.DesktopOverlay";
    constexpr UINT kTrayMessage = WM_APP + 10;
    constexpr UINT kNewFrameMessage = WM_APP + 11;
    constexpr UINT kRefreshMaskMessage = WM_APP + 12;
    constexpr UINT kErrorMessage = WM_APP + 13;
    constexpr UINT_PTR kCaptureRestartTimerId = 0xF061;
    constexpr UINT kCaptureRestartDelayMs = 1800;
    constexpr UINT kHotkeyToggle = 1;
    constexpr UINT kHotkeyExit = 2;
    constexpr UINT kHotkeyIncreaseBlur = 3;
    constexpr UINT kHotkeyDecreaseBlur = 4;
    constexpr UINT kMenuToggle = 1001;
    constexpr UINT kMenuExit = 1002;
    constexpr UINT kMenuIncreaseBlur = 1003;
    constexpr UINT kMenuDecreaseBlur = 1004;
    constexpr UINT kMenuStartup = 1005;
    constexpr UINT kWdaExcludeFromCapture = 0x00000011;
    constexpr int kTopSafeAreaPx = 30;       // Keeps the user's macOS-style top bar clear.
    constexpr int kMinBlurLevel = 1;
    constexpr int kMaxBlurLevel = 5;
    constexpr int kInitialBlurLevel = 1;

    HWND g_hostWindow = nullptr;
    HWND g_overlayWindow = nullptr;
    std::atomic<bool> g_refreshMessagePending{ false };
    constexpr wchar_t kSingleInstanceMutexName[] = L"Local\\FocusGlass.SingleInstance.v1";

    std::filesystem::path LogPath()
    {
        wchar_t* localAppData = nullptr;
        size_t length = 0;
        std::filesystem::path result = L"FocusGlass.log";
        if (_wdupenv_s(&localAppData, &length, L"LOCALAPPDATA") == 0 && localAppData)
        {
            result = std::filesystem::path(localAppData) / L"FocusGlass" / L"FocusGlass.log";
            free(localAppData);
        }
        return result;
    }

    void Log(const std::wstring& message)
    {
        try
        {
            const auto path = LogPath();
            std::filesystem::create_directories(path.parent_path());
            std::wofstream stream(path, std::ios::app);
            if (stream)
            {
                SYSTEMTIME time{};
                GetLocalTime(&time);
                stream << L"[" << time.wYear << L"-" << time.wMonth << L"-" << time.wDay
                    << L" " << time.wHour << L":" << time.wMinute << L":" << time.wSecond
                    << L"] " << message << L"\n";
            }
        }
        catch (...) { }
    }

    bool RegisterAppHotKey(HWND window, UINT id, UINT modifiers, UINT virtualKey,
        const wchar_t* description)
    {
        if (RegisterHotKey(window, id, modifiers, virtualKey))
            return true;

        const DWORD error = GetLastError();
        Log(std::wstring(L"Could not register ") + description +
            L" (Win32 error " + std::to_wstring(error) + L").");
        return false;
    }

    struct MonitorInfo
    {
        HMONITOR handle{};
        RECT bounds{};
        int width{};
        int height{};
    };

    MonitorInfo GetPrimaryMonitor()
    {
        MonitorInfo result{};
        result.handle = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info{ sizeof(info) };
        if (!result.handle || !GetMonitorInfoW(result.handle, &info))
            throw std::runtime_error("Could not read primary monitor information.");
        result.bounds = info.rcMonitor;
        result.width = result.bounds.right - result.bounds.left;
        result.height = result.bounds.bottom - result.bounds.top;
        if (result.width <= 0 || result.height <= 0)
            throw std::runtime_error("Primary monitor has an invalid size.");
        return result;
    }

    class CaptureEngine : public std::enable_shared_from_this<CaptureEngine>
    {
    public:
        struct FrameSnapshot
        {
            wgc::Direct3D11CaptureFrame frame{ nullptr };
            winrt::com_ptr<ID3D11Texture2D> texture;
            UINT width{};
            UINT height{};

            ~FrameSnapshot()
            {
                if (frame)
                {
                    try { frame.Close(); }
                    catch (...) { }
                }
            }
        };

        explicit CaptureEngine(HWND notifyWindow) : m_notifyWindow(notifyWindow) { }

        void Start(const MonitorInfo& monitor)
        {
            m_monitor = monitor;
            m_stopping.store(false);
            m_frameMessagePending.store(false);

            if (!wgc::GraphicsCaptureSession::IsSupported())
                throw std::runtime_error("Windows Graphics Capture is not available on this PC.");

            UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
            D3D_FEATURE_LEVEL levels[] = {
                D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
            };
            D3D_FEATURE_LEVEL chosen{};
            HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                m_d3dDevice.put(), &chosen, m_d3dContext.put());
            winrt::check_hresult(hr);

            winrt::com_ptr<IDXGIDevice> dxgiDevice;
            winrt::check_hresult(m_d3dDevice->QueryInterface(__uuidof(IDXGIDevice), dxgiDevice.put_void()));
            winrt::check_hresult(::CreateDirect3D11DeviceFromDXGIDevice(
                dxgiDevice.get(), reinterpret_cast<::IInspectable**>(winrt::put_abi(m_winrtDevice))));

            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, ::IGraphicsCaptureItemInterop>();
            winrt::check_hresult(interop->CreateForMonitor(monitor.handle,
                winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(m_item)));

            const auto size = m_item.Size();
            m_framePool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                m_winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
            m_session = m_framePool.CreateCaptureSession(m_item);
            m_session.IsCursorCaptureEnabled(false);
            if (auto session3 = m_session.try_as<wgc::IGraphicsCaptureSession3>())
                session3.IsBorderRequired(false);

            std::weak_ptr<CaptureEngine> weak = shared_from_this();
            m_frameToken = m_framePool.FrameArrived([weak](
                const wgc::Direct3D11CaptureFramePool& sender,
                const winrt::Windows::Foundation::IInspectable&)
            {
                if (auto self = weak.lock())
                    self->OnFrameArrived(sender);
            });

            m_session.StartCapture();
            Log(L"Windows Graphics Capture started; frames will stay on the GPU.");
        }

        void Stop() noexcept
        {
            m_stopping.store(true);
            try
            {
                if (m_framePool)
                    m_framePool.FrameArrived(m_frameToken);
                if (m_session) m_session.Close();
                if (m_framePool) m_framePool.Close();
            }
            catch (...) { }

            m_session = nullptr;
            m_framePool = nullptr;
            {
                std::lock_guard<std::mutex> lock(m_frameMutex);
                m_latestFrame.reset();
            }
            m_frameMessagePending.store(false);
            m_winrtDevice = nullptr;
            m_d3dContext = nullptr;
            m_d3dDevice = nullptr;
        }

        ID3D11Device* Device() const noexcept { return m_d3dDevice.get(); }
        ID3D11DeviceContext* Context() const noexcept { return m_d3dContext.get(); }

        bool GetLatestFrame(std::shared_ptr<FrameSnapshot>& frame)
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            frame = m_latestFrame;
            return frame && frame->texture.get() != nullptr;
        }

        void ClearFrameMessagePending() noexcept
        {
            m_frameMessagePending.store(false, std::memory_order_release);
        }

    private:
        void OnFrameArrived(const wgc::Direct3D11CaptureFramePool& sender)
        {
            if (m_stopping.load(std::memory_order_acquire))
                return;

            try
            {
                auto capturedFrame = sender.TryGetNextFrame();
                if (!capturedFrame)
                    return;

                auto snapshot = std::make_shared<FrameSnapshot>();
                snapshot->frame = capturedFrame;

                auto surface = capturedFrame.Surface();
                auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                winrt::check_hresult(access->GetInterface(
                    __uuidof(ID3D11Texture2D), snapshot->texture.put_void()));

                D3D11_TEXTURE2D_DESC desc{};
                snapshot->texture->GetDesc(&desc);
                if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
                    desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
                    throw std::runtime_error("Unexpected Windows Graphics Capture pixel format.");

                snapshot->width = desc.Width;
                snapshot->height = desc.Height;

                // Keep the WGC frame alive until CopyResource has consumed its texture.
                {
                    std::lock_guard<std::mutex> lock(m_frameMutex);
                    m_latestFrame = std::move(snapshot);
                }

                // Coalesce frame notifications instead of queuing stale frames behind the UI.
                if (!m_frameMessagePending.exchange(true, std::memory_order_acq_rel))
                {
                    if (!PostMessageW(m_notifyWindow, kNewFrameMessage, 0, 0))
                        m_frameMessagePending.store(false, std::memory_order_release);
                }
            }
            catch (const winrt::hresult_error& e)
            {
                Log(std::wstring(L"Capture callback failed: ") + e.message().c_str());
                PostMessageW(m_notifyWindow, kErrorMessage, 0, 0);
            }
            catch (const std::exception& e)
            {
                Log(std::wstring(L"Capture callback failed: ") + winrt::to_hstring(e.what()).c_str());
                PostMessageW(m_notifyWindow, kErrorMessage, 0, 0);
            }
            catch (...)
            {
                Log(L"Capture callback failed with an unknown error.");
                PostMessageW(m_notifyWindow, kErrorMessage, 0, 0);
            }
        }

        HWND m_notifyWindow{};
        MonitorInfo m_monitor{};
        std::atomic<bool> m_stopping{ false };
        std::atomic<bool> m_frameMessagePending{ false };
        winrt::com_ptr<ID3D11Device> m_d3dDevice;
        winrt::com_ptr<ID3D11DeviceContext> m_d3dContext;
        wd3d::IDirect3DDevice m_winrtDevice{ nullptr };
        wgc::GraphicsCaptureItem m_item{ nullptr };
        wgc::Direct3D11CaptureFramePool m_framePool{ nullptr };
        wgc::GraphicsCaptureSession m_session{ nullptr };
        winrt::event_token m_frameToken{};
        std::mutex m_frameMutex;
        std::shared_ptr<FrameSnapshot> m_latestFrame;
    };


    bool GetVisibleFrameBounds(HWND hwnd, RECT& rect)
    {
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect))))
            return true;
        return GetWindowRect(hwnd, &rect) != FALSE;
    }

    bool IsVisibleOwnedPopup(HWND candidate, HWND foreground)
    {
        if (candidate == foreground || !IsWindowVisible(candidate) || IsIconic(candidate))
            return false;

        // Keep only popups owned by the foreground window (or one of its owned
        // popups) clear. Unrelated topmost/background windows stay behind the blur.
        HWND owner = GetWindow(candidate, GW_OWNER);
        for (int depth = 0; owner && depth < 16; ++depth)
        {
            if (owner == foreground) return true;
            owner = GetWindow(owner, GW_OWNER);
        }
        return false;
    }

    struct OwnedPopupContext
    {
        HWND foreground{};
        std::vector<RECT>* regions{};
    };

    BOOL CALLBACK EnumOwnedPopups(HWND hwnd, LPARAM parameter)
    {
        auto* context = reinterpret_cast<OwnedPopupContext*>(parameter);
        if (!IsVisibleOwnedPopup(hwnd, context->foreground))
            return TRUE;

        RECT rect{};
        if (GetVisibleFrameBounds(hwnd, rect))
            context->regions->push_back(rect);
        return TRUE;
    }


    bool RectanglesIntersect(const RECT& first, const RECT& second)
    {
        return first.left < second.right && first.right > second.left &&
            first.top < second.bottom && first.bottom > second.top;
    }

    bool RectanglesEqual(const RECT& first, const RECT& second)
    {
        return first.left == second.left && first.top == second.top &&
            first.right == second.right && first.bottom == second.bottom;
    }

    struct TopLevelWindowRecord
    {
        HWND hwnd{};
        RECT bounds{};
    };

    struct TopLevelWindowContext
    {
        HWND foreground{};
        std::vector<TopLevelWindowRecord>* windows{};
    };

    BOOL CALLBACK EnumTopLevelApplicationWindows(HWND hwnd, LPARAM parameter)
    {
        auto* context = reinterpret_cast<TopLevelWindowContext*>(parameter);
        if (!context || !context->windows || !IsWindowVisible(hwnd) || IsIconic(hwnd))
            return TRUE;

        if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow() ||
            hwnd == g_hostWindow || hwnd == g_overlayWindow)
            return TRUE;

        // The focused window is always retained. Other candidates must be
        // independent application windows, not owned dialogs or utility tools.
        if (hwnd != context->foreground)
        {
            const LONG_PTR extendedStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((extendedStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0 ||
                GetWindow(hwnd, GW_OWNER) != nullptr)
                return TRUE;
        }

        wchar_t className[128]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));
        if (wcscmp(className, L"Progman") == 0 ||
            wcscmp(className, L"WorkerW") == 0 ||
            wcscmp(className, L"Shell_TrayWnd") == 0 ||
            wcscmp(className, L"Shell_SecondaryTrayWnd") == 0)
            return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
            cloaked != 0)
            return TRUE;

        RECT bounds{};
        if (GetVisibleFrameBounds(hwnd, bounds) &&
            bounds.right > bounds.left && bounds.bottom > bounds.top)
            context->windows->push_back({ hwnd, bounds });

        return TRUE;
    }

    struct WindowLayout
    {
        bool shouldBlur{};
        std::vector<RECT> clearRegions;
    };

    WindowLayout BuildWindowLayout(HWND foreground, const RECT& foregroundRect,
        const MonitorInfo& monitor)
    {
        WindowLayout layout;
        std::vector<TopLevelWindowRecord> windows;
        TopLevelWindowContext windowContext{ foreground, &windows };
        EnumWindows(EnumTopLevelApplicationWindows, reinterpret_cast<LPARAM>(&windowContext));

        // EnumWindows returns top-level windows in z-order (front to back).
        // Only windows below the active window can be its background.
        const auto active = std::find_if(windows.begin(), windows.end(),
            [foreground](const TopLevelWindowRecord& window) { return window.hwnd == foreground; });
        if (active == windows.end())
            return layout;

        const size_t activeIndex = static_cast<size_t>(std::distance(windows.begin(), active));
        bool hasOverlappingBackground = false;
        for (size_t index = activeIndex + 1; index < windows.size(); ++index)
        {
            if (RectanglesIntersect(foregroundRect, windows[index].bounds))
            {
                hasOverlappingBackground = true;
                break;
            }
        }

        // Side-by-side windows are intentional simultaneous workspaces.
        // With no lower-z-order app window under the foreground window, do not
        // create the blur overlay at all.
        if (!hasOverlappingBackground)
            return layout;

        layout.shouldBlur = true;
        layout.clearRegions.push_back(foregroundRect);

        // Preserve independent windows that sit beside the active window.
        // Only geometrically overlapping windows behind the active window
        // remain under the blurred backdrop.
        for (size_t index = activeIndex + 1; index < windows.size(); ++index)
        {
            if (!RectanglesIntersect(foregroundRect, windows[index].bounds))
                layout.clearRegions.push_back(windows[index].bounds);
        }

        // Keep popups owned by the foreground application sharp.
        OwnedPopupContext popupContext{ foreground, &layout.clearRegions };
        EnumWindows(EnumOwnedPopups, reinterpret_cast<LPARAM>(&popupContext));

        // Keep the Windows taskbar and secondary taskbars crisp.
        struct TaskbarContext { std::vector<RECT>* regions; } taskbarContext{ &layout.clearRegions };
        EnumWindows([](HWND hwnd, LPARAM param) -> BOOL
        {
            wchar_t className[128]{};
            GetClassNameW(hwnd, className, ARRAYSIZE(className));
            if (wcscmp(className, L"Shell_TrayWnd") == 0 ||
                wcscmp(className, L"Shell_SecondaryTrayWnd") == 0)
            {
                RECT rect{};
                if (GetWindowRect(hwnd, &rect))
                    reinterpret_cast<TaskbarContext*>(param)->regions->push_back(rect);
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&taskbarContext));

        // Preserve the user's custom macOS-style menu bar near the top edge.
        layout.clearRegions.push_back(RECT{ monitor.bounds.left, monitor.bounds.top,
            monitor.bounds.right, std::min(monitor.bounds.bottom, monitor.bounds.top + kTopSafeAreaPx) });
        return layout;
    }

    std::filesystem::path GetStartupShortcutPath()
    {
        PWSTR startupFolder = nullptr;
        winrt::check_hresult(SHGetKnownFolderPath(
            FOLDERID_Startup, KF_FLAG_CREATE, nullptr, &startupFolder));

        std::filesystem::path folder(startupFolder);
        CoTaskMemFree(startupFolder);
        return folder / L"FocusGlass.lnk";
    }

    std::filesystem::path GetCurrentExecutablePath()
    {
        std::wstring buffer(32768, L'\0');
        const DWORD length = GetModuleFileNameW(
            nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0 || length >= buffer.size())
            throw std::runtime_error("Could not determine the FocusGlass executable path.");

        buffer.resize(length);
        return std::filesystem::path(buffer);
    }

    bool IsStartupShortcutEnabled() noexcept
    {
        try
        {
            const auto path = GetStartupShortcutPath();
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
        }
        catch (...)
        {
            return false;
        }
    }

    void SetStartupShortcutEnabled(bool enabled)
    {
        const auto shortcutPath = GetStartupShortcutPath();
        if (!enabled)
        {
            if (!DeleteFileW(shortcutPath.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
                throw std::runtime_error("Could not remove the FocusGlass Startup shortcut (Windows error " +
                    std::to_string(GetLastError()) + ").");
            return;
        }

        const auto executablePath = GetCurrentExecutablePath();
        const auto temporaryPath = std::filesystem::path(shortcutPath.wstring() + L".tmp");
        DeleteFileW(temporaryPath.c_str());

        winrt::com_ptr<IShellLinkW> shellLink;
        winrt::check_hresult(CoCreateInstance(
            CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
            __uuidof(IShellLinkW), shellLink.put_void()));
        winrt::check_hresult(shellLink->SetPath(executablePath.c_str()));
        winrt::check_hresult(shellLink->SetWorkingDirectory(executablePath.parent_path().c_str()));
        winrt::check_hresult(shellLink->SetDescription(L"Start FocusGlass when you sign in to Windows"));

        winrt::com_ptr<IPersistFile> persistFile;
        winrt::check_hresult(shellLink->QueryInterface(
            __uuidof(IPersistFile), persistFile.put_void()));
        winrt::check_hresult(persistFile->Save(temporaryPath.c_str(), TRUE));

        if (!MoveFileExW(temporaryPath.c_str(), shortcutPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            const DWORD error = GetLastError();
            DeleteFileW(temporaryPath.c_str());
            throw std::runtime_error("Could not install the FocusGlass Startup shortcut (Windows error " +
                std::to_string(error) + ").");
        }
    }

    class App
    {
    public:
        ~App() { Shutdown(); }

        int Run(HINSTANCE instance)
        {
            m_instance = instance;
            m_monitor = GetPrimaryMonitor();
            RegisterHostWindow();
            RegisterOverlayWindow();

            // A capture-excluded overlay is mandatory. If Windows refuses this, do not show it.
            if (!SetWindowDisplayAffinity(m_overlay, kWdaExcludeFromCapture))
                throw std::runtime_error("Windows could not exclude the overlay from screen capture. The effect was not started.");

            RegisterAppHotKey(m_host, kHotkeyToggle, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'B',
                L"Ctrl+Alt+B pause/resume hotkey");
            RegisterAppHotKey(m_host, kHotkeyExit, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'Q',
                L"Ctrl+Alt+Q exit hotkey");
            RegisterAppHotKey(m_host, kHotkeyIncreaseBlur, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_UP,
                L"Ctrl+Alt+Up blur-increase hotkey");
            RegisterAppHotKey(m_host, kHotkeyDecreaseBlur, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, VK_DOWN,
                L"Ctrl+Alt+Down blur-decrease hotkey");

            m_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_locationHook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_windowStateHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_layoutCacheEnabled = m_foregroundHook && m_locationHook && m_windowStateHook;
            if (!m_layoutCacheEnabled)
                Log(L"One or more window event hooks could not be installed; using per-frame window detection.");

            m_capture = std::make_shared<CaptureEngine>(m_host);
            m_capture->Start(m_monitor);
            m_compositor = std::make_unique<focusglass::GpuCompositor>(
                m_capture->Device(), m_capture->Context(), m_overlay,
                m_monitor.width, m_monitor.height);
            AddTrayIcon();
            m_enabled = true;
            ShowOverlay();
            Log(L"FocusGlass v1.0.0 started. GPU Gaussian blur and DirectComposition are active; blur level defaults to 1/5.");

            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            Shutdown();
            return static_cast<int>(message.wParam);
        }

    private:
        static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD event, HWND,
            LONG idObject, LONG idChild, DWORD, DWORD)
        {
            if (!g_hostWindow)
                return;

            const bool foregroundChanged = event == EVENT_SYSTEM_FOREGROUND;
            const bool topLevelWindowChanged =
                (event == EVENT_OBJECT_LOCATIONCHANGE ||
                    (event >= EVENT_OBJECT_CREATE && event <= EVENT_OBJECT_REORDER)) &&
                idObject == OBJID_WINDOW && idChild == CHILDID_SELF;

            if (!foregroundChanged && !topLevelWindowChanged)
                return;

            // Window moves can generate many accessibility events. Coalesce them
            // into one UI-thread refresh instead of growing the message queue.
            if (!g_refreshMessagePending.exchange(true, std::memory_order_acq_rel))
            {
                if (!PostMessageW(g_hostWindow, kRefreshMaskMessage, 0, 0))
                    g_refreshMessagePending.store(false, std::memory_order_release);
            }
        }

        static LRESULT CALLBACK HostWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            App* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (message == WM_NCCREATE)
            {
                auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
                self = static_cast<App*>(create->lpCreateParams);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);

            switch (message)
            {
            case WM_HOTKEY:
                if (wParam == kHotkeyToggle) self->Toggle();
                else if (wParam == kHotkeyExit) { self->m_exitRequested = true; DestroyWindow(hwnd); }
                else if (wParam == kHotkeyIncreaseBlur) self->AdjustBlur(+1);
                else if (wParam == kHotkeyDecreaseBlur) self->AdjustBlur(-1);
                return 0;
            case WM_COMMAND:
                if (LOWORD(wParam) == kMenuToggle) self->Toggle();
                else if (LOWORD(wParam) == kMenuExit) { self->m_exitRequested = true; DestroyWindow(hwnd); }
                else if (LOWORD(wParam) == kMenuIncreaseBlur) self->AdjustBlur(+1);
                else if (LOWORD(wParam) == kMenuDecreaseBlur) self->AdjustBlur(-1);
                else if (LOWORD(wParam) == kMenuStartup) self->ToggleStartupSetting();
                return 0;
            case kTrayMessage:
                if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) self->ShowTrayMenu();
                else if (lParam == WM_LBUTTONUP) self->Toggle();
                return 0;
            case kNewFrameMessage:
                if (self->m_capture) self->m_capture->ClearFrameMessagePending();
                self->RenderLatest();
                return 0;
            case kRefreshMaskMessage:
                g_refreshMessagePending.store(false, std::memory_order_release);
                self->m_layoutDirty = true;
                self->RenderLatest();
                return 0;
            case kErrorMessage:
                self->HideOverlay();
                self->m_enabled = false;
                self->m_compositor.reset();
                if (self->m_capture) self->m_capture->Stop();
                self->m_capture.reset();
                self->UpdateTrayTip(L"FocusGlass - stopped after capture error");
                return 0;
            case WM_POWERBROADCAST:
                if (wParam == PBT_APMSUSPEND)
                {
                    self->HandleSystemSuspend();
                    return TRUE;
                }
                if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)
                {
                    self->ScheduleCaptureRestart();
                    return TRUE;
                }
                break;
            case WM_TIMER:
                if (wParam == kCaptureRestartTimerId)
                {
                    KillTimer(hwnd, kCaptureRestartTimerId);
                    self->RestoreAfterSystemChange();
                    return 0;
                }
                break;
            case WM_DISPLAYCHANGE:
            {
                // Sleep/resume and monitor topology changes can invalidate WGC/D3D resources.
                // Keep the process and tray icon alive, then rebuild after Windows settles.
                const bool shouldRestore = self->m_enabled || self->m_restoreAfterSystemChange;
                self->m_restoreAfterSystemChange = shouldRestore;
                self->StopGraphicsResources();
                self->m_layoutDirty = true;
                self->m_cachedForegroundWindow = nullptr;
                Log(L"Display configuration changed. Capture resources released.");
                if (shouldRestore)
                    self->ScheduleCaptureRestart();
                else
                    self->UpdateTrayTip(L"FocusGlass - paused after display change");
                return 0;
            }
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
        {
            if (message == WM_NCHITTEST)
                return HTTRANSPARENT;
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        void RegisterHostWindow()
        {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = HostWndProc;
            wc.hInstance = m_instance;
            wc.lpszClassName = kAppClass;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            RegisterClassExW(&wc);
            m_host = CreateWindowExW(0, kAppClass, L"FocusGlass host", WS_OVERLAPPED,
                0, 0, 0, 0, nullptr, nullptr, m_instance, this);
            if (!m_host) throw std::runtime_error("Could not create FocusGlass host window.");
            g_hostWindow = m_host;
        }

        void RegisterOverlayWindow()
        {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = OverlayWndProc;
            wc.hInstance = m_instance;
            wc.lpszClassName = kOverlayClass;
            RegisterClassExW(&wc);

            // DirectComposition owns the visual surface; the HWND has no separate layered bitmap.
            // DirectComposition supports layered HWND targets. Layered + transparent
            // provides reliable click-through to background applications.
            const DWORD exStyle = WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
            m_overlay = CreateWindowExW(exStyle, kOverlayClass, L"FocusGlass GPU backdrop", WS_POPUP,
                m_monitor.bounds.left, m_monitor.bounds.top, m_monitor.width, m_monitor.height,
                nullptr, nullptr, m_instance, nullptr);
            if (!m_overlay)
                throw std::runtime_error("Could not create the DirectComposition overlay window.");
            if (!SetLayeredWindowAttributes(m_overlay, 0, 255, LWA_ALPHA))
                throw std::runtime_error("Could not initialize the layered DirectComposition overlay.");
            g_overlayWindow = m_overlay;
        }

        void AddTrayIcon()
        {
            m_tray = {};
            m_tray.cbSize = sizeof(m_tray);
            m_tray.hWnd = m_host;
            m_tray.uID = 1;
            m_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
            m_tray.uCallbackMessage = kTrayMessage;
            m_tray.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            wcscpy_s(m_tray.szTip, L"FocusGlass - active (Ctrl+Alt+B to pause)");
            Shell_NotifyIconW(NIM_ADD, &m_tray);
        }

        void UpdateTrayTip(const wchar_t* tip)
        {
            if (!m_tray.hWnd) return;
            m_tray.uFlags = NIF_TIP;
            wcsncpy_s(m_tray.szTip, tip, _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &m_tray);
        }

        void ShowTrayMenu()
        {
            POINT point{};
            GetCursorPos(&point);
            HMENU menu = CreatePopupMenu();
            if (!menu) return;
            const int level = m_blurLevel->load(std::memory_order_relaxed);
            const UINT increaseFlags = MF_STRING | (level >= kMaxBlurLevel ? MF_GRAYED : 0);
            const UINT decreaseFlags = MF_STRING | (level <= kMinBlurLevel ? MF_GRAYED : 0);
            AppendMenuW(menu, increaseFlags, kMenuIncreaseBlur, L"Increase blur  (Ctrl+Alt+Up)");
            AppendMenuW(menu, decreaseFlags, kMenuDecreaseBlur, L"Decrease blur  (Ctrl+Alt+Down)");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kMenuToggle, m_enabled ? L"Pause focus blur" : L"Resume focus blur");
            const UINT startupFlags = MF_STRING | (IsStartupShortcutEnabled() ? MF_CHECKED : 0);
            AppendMenuW(menu, startupFlags, kMenuStartup, L"Start with Windows");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit FocusGlass");
            HideOverlay();
            SetForegroundWindow(m_host);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, point.x, point.y, 0, m_host, nullptr);
            DestroyMenu(menu);
            if (m_enabled && !m_exitRequested) ShowOverlay();
        }

        void ToggleStartupSetting()
        {
            const bool enable = !IsStartupShortcutEnabled();
            try
            {
                SetStartupShortcutEnabled(enable);
                if (IsStartupShortcutEnabled() != enable)
                    throw std::runtime_error("Windows did not confirm the requested Startup setting.");

                ShowBlurNotification(enable
                    ? L"FocusGlass will start when you sign in."
                    : L"FocusGlass will no longer start automatically.");
                Log(enable
                    ? L"Automatic startup enabled for the current Windows user."
                    : L"Automatic startup disabled for the current Windows user.");
            }
            catch (const winrt::hresult_error& error)
            {
                const auto message = error.message();
                Log(std::wstring(L"Could not update automatic startup: ") + message.c_str());
                MessageBoxW(m_host, message.c_str(), L"FocusGlass startup setting",
                    MB_ICONERROR | MB_OK);
            }
            catch (const std::exception& error)
            {
                const auto message = winrt::to_hstring(error.what());
                Log(std::wstring(L"Could not update automatic startup: ") + message.c_str());
                MessageBoxW(m_host, message.c_str(), L"FocusGlass startup setting",
                    MB_ICONERROR | MB_OK);
            }
        }

        void AdjustBlur(int delta)
        {
            const int current = m_blurLevel->load(std::memory_order_relaxed);
            const int next = std::clamp(current + delta, kMinBlurLevel, kMaxBlurLevel);
            if (next == current)
            {
                ShowBlurNotification(current >= kMaxBlurLevel
                    ? L"Maximum blur strength reached."
                    : L"Minimum blur strength reached.");
                return;
            }

            m_blurLevel->store(next, std::memory_order_relaxed);
            const std::wstring status = L"FocusGlass - " + std::to_wstring(next) +
                L"/5 blur (Ctrl+Alt+Up/Down)";
            UpdateTrayTip(status.c_str());

            const std::wstring message = L"Blur strength: " + std::to_wstring(next) + L"/5";
            ShowBlurNotification(message.c_str());
            Log(L"Blur strength changed to " + std::to_wstring(next) + L"/10.");
        }

        void ShowBlurNotification(const wchar_t* message)
        {
            if (!m_tray.hWnd) return;
            NOTIFYICONDATAW notification = m_tray;
            notification.uFlags = NIF_INFO;
            wcscpy_s(notification.szInfoTitle, L"FocusGlass");
            wcsncpy_s(notification.szInfo, message, _TRUNCATE);
            notification.dwInfoFlags = NIIF_INFO;
            notification.uTimeout = 1500;
            Shell_NotifyIconW(NIM_MODIFY, &notification);
        }

        void StopGraphicsResources() noexcept
        {
            m_enabled = false;
            HideOverlay();
            m_compositor.reset();
            if (m_capture) m_capture->Stop();
            m_capture.reset();
        }

        void HandleSystemSuspend() noexcept
        {
            m_restoreAfterSystemChange = m_enabled || m_restoreAfterSystemChange;
            StopGraphicsResources();
            Log(m_restoreAfterSystemChange
                ? L"System is suspending. GPU capture resources released; automatic recovery is armed."
                : L"System is suspending while FocusGlass is paused.");
            UpdateTrayTip(m_restoreAfterSystemChange
                ? L"FocusGlass - suspended; will restore after resume"
                : L"FocusGlass - paused");
        }

        void ScheduleCaptureRestart()
        {
            if (!m_restoreAfterSystemChange)
                return;

            if (SetTimer(m_host, kCaptureRestartTimerId, kCaptureRestartDelayMs, nullptr) == 0)
            {
                const DWORD error = GetLastError();
                Log(L"Could not schedule automatic capture recovery (Win32 error " +
                    std::to_wstring(error) + L").");
                UpdateTrayTip(L"FocusGlass - automatic recovery failed; use Ctrl+Alt+B");
                return;
            }

            Log(L"Automatic capture recovery scheduled after system resume/display change.");
            UpdateTrayTip(L"FocusGlass - restoring after system change");
        }

        void RestoreAfterSystemChange()
        {
            if (!m_restoreAfterSystemChange)
                return;

            m_restoreAfterSystemChange = false;
            Log(L"Reinitializing monitor capture and GPU compositor after system resume/display change.");
            Toggle();
            if (m_enabled)
                Log(L"FocusGlass automatically recovered after system resume/display change.");
        }

        void Toggle()
        {
            if (m_enabled)
            {
                m_enabled = false;
                HideOverlay();
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                UpdateTrayTip(L"FocusGlass - paused (Ctrl+Alt+B to resume)");
                return;
            }

            try
            {
                // A manual resume also cancels any pending automatic restart.
                KillTimer(m_host, kCaptureRestartTimerId);
                m_restoreAfterSystemChange = false;
                m_monitor = GetPrimaryMonitor();
                m_layoutDirty = true;
                m_cachedForegroundWindow = nullptr;
                m_capture = std::make_shared<CaptureEngine>(m_host);
                m_capture->Start(m_monitor);
                m_compositor = std::make_unique<focusglass::GpuCompositor>(
                    m_capture->Device(), m_capture->Context(), m_overlay,
                    m_monitor.width, m_monitor.height);
                m_enabled = true;
                ShowOverlay();
                UpdateTrayTip(L"FocusGlass - GPU blur active (Ctrl+Alt+B to pause)");
            }
            catch (const std::exception& e)
            {
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                m_enabled = false;
                HideOverlay();
                Log(std::wstring(L"Could not resume GPU blur: ") + winrt::to_hstring(e.what()).c_str());
                UpdateTrayTip(L"FocusGlass - could not resume; see log");
            }
            catch (...)
            {
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                m_enabled = false;
                HideOverlay();
                Log(L"Could not resume GPU blur due to an unknown error.");
                UpdateTrayTip(L"FocusGlass - could not resume; see log");
            }
        }

        void ShowOverlay()
        {
            if (!m_overlay) return;
            ShowWindow(m_overlay, SW_SHOWNOACTIVATE);
            SetWindowPos(m_overlay, HWND_TOPMOST, m_monitor.bounds.left, m_monitor.bounds.top,
                m_monitor.width, m_monitor.height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            RenderLatest();
        }

        void HideOverlay()
        {
            if (m_overlay) ShowWindow(m_overlay, SW_HIDE);
        }

        void RenderLatest()
        {
            if (!m_enabled || !m_capture || !m_compositor || !m_overlay)
                return;

            std::shared_ptr<CaptureEngine::FrameSnapshot> frame;
            if (!m_capture->GetLatestFrame(frame) || !frame || frame->texture.get() == nullptr)
                return;

            HWND foreground = GetForegroundWindow();
            if (!foreground || foreground == m_host || foreground == m_overlay ||
                foreground == GetShellWindow())
            {
                HideOverlay();
                return;
            }

            RECT foregroundRect{};
            if (!GetVisibleFrameBounds(foreground, foregroundRect) ||
                foregroundRect.right <= m_monitor.bounds.left || foregroundRect.left >= m_monitor.bounds.right ||
                foregroundRect.bottom <= m_monitor.bounds.top || foregroundRect.top >= m_monitor.bounds.bottom)
            {
                // Never apply this primary-monitor overlay when focus is elsewhere.
                m_layoutDirty = true;
                m_cachedForegroundWindow = nullptr;
                HideOverlay();
                return;
            }

            // Window geometry and z-order change far less often than captured
            // desktop frames. Rebuild the layout only when a relevant WinEvent
            // arrives, foreground changes, or the active frame bounds differ.
            if (!m_layoutCacheEnabled || m_layoutDirty ||
                m_cachedForegroundWindow != foreground ||
                !RectanglesEqual(m_cachedForegroundRect, foregroundRect))
            {
                m_cachedLayout = BuildWindowLayout(foreground, foregroundRect, m_monitor);
                m_cachedForegroundWindow = foreground;
                m_cachedForegroundRect = foregroundRect;
                m_layoutDirty = false;
            }

            const WindowLayout& layout = m_cachedLayout;
            if (!layout.shouldBlur)
            {
                HideOverlay();
                return;
            }

            try
            {
                // The retained WGC frame keeps the source texture valid until the GPU copy completes.
                m_compositor->Render(frame->texture.get(), m_monitor.bounds, layout.clearRegions,
                    m_blurLevel->load(std::memory_order_relaxed));
                ShowWindow(m_overlay, SW_SHOWNOACTIVATE);
            }
            catch (const winrt::hresult_error& e)
            {
                Log(std::wstring(L"GPU compositor failed: ") + e.message().c_str());
                HideOverlay();
                m_enabled = false;
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                UpdateTrayTip(L"FocusGlass - stopped after GPU error; see log");
            }
            catch (const std::exception& e)
            {
                Log(std::wstring(L"GPU compositor failed: ") + winrt::to_hstring(e.what()).c_str());
                HideOverlay();
                m_enabled = false;
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                UpdateTrayTip(L"FocusGlass - stopped after GPU error; see log");
            }
        }

        void Shutdown() noexcept
        {
            if (m_shutdown) return;
            m_shutdown = true;
            m_compositor.reset();
            if (m_capture) m_capture->Stop();
            m_capture.reset();
            HideOverlay();
            if (m_foregroundHook) UnhookWinEvent(m_foregroundHook);
            if (m_locationHook) UnhookWinEvent(m_locationHook);
            if (m_windowStateHook) UnhookWinEvent(m_windowStateHook);
            g_refreshMessagePending.store(false, std::memory_order_release);
            UnregisterHotKey(m_host, kHotkeyToggle);
            UnregisterHotKey(m_host, kHotkeyExit);
            UnregisterHotKey(m_host, kHotkeyIncreaseBlur);
            UnregisterHotKey(m_host, kHotkeyDecreaseBlur);
            if (m_tray.hWnd) Shell_NotifyIconW(NIM_DELETE, &m_tray);
            if (m_overlay) DestroyWindow(m_overlay);
            if (m_host) DestroyWindow(m_host);
            g_overlayWindow = nullptr;
            g_hostWindow = nullptr;
            Log(L"FocusGlass shut down cleanly.");
        }

        HINSTANCE m_instance{};
        HWND m_host{};
        HWND m_overlay{};
        MonitorInfo m_monitor{};
        HWINEVENTHOOK m_foregroundHook{};
        HWINEVENTHOOK m_locationHook{};
        HWINEVENTHOOK m_windowStateHook{};
        NOTIFYICONDATAW m_tray{};
        std::unique_ptr<focusglass::GpuCompositor> m_compositor;
        WindowLayout m_cachedLayout{};
        HWND m_cachedForegroundWindow{};
        RECT m_cachedForegroundRect{};
        bool m_layoutCacheEnabled{ false };
        bool m_layoutDirty{ true };
        bool m_enabled{ false };
        bool m_shutdown{ false };
        bool m_exitRequested{ false };
        bool m_restoreAfterSystemChange{ false };
        std::shared_ptr<std::atomic<int>> m_blurLevel{
            std::make_shared<std::atomic<int>>(kInitialBlurLevel) };
        std::shared_ptr<CaptureEngine> m_capture;
    };
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    // Multiple copies create competing capture sessions and layered overlays.
    // Enforce a single process-wide instance before creating windows or hotkeys.
    SetLastError(ERROR_SUCCESS);
    HANDLE singletonMutex = CreateMutexW(nullptr, FALSE, kSingleInstanceMutexName);
    if (!singletonMutex)
    {
        const DWORD error = GetLastError();
        const std::wstring message = L"Could not create the FocusGlass single-instance guard. Win32 error " +
            std::to_wstring(error) + L".";
        MessageBoxW(nullptr, message.c_str(), L"FocusGlass startup error", MB_ICONERROR | MB_OK);
        return 1;
    }

    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(singletonMutex);
        MessageBoxW(nullptr,
            L"FocusGlass is already running. Use the existing instance. If it is unresponsive, close all FocusGlass.exe processes in Task Manager and launch it again.",
            L"FocusGlass is already running", MB_ICONINFORMATION | MB_OK);
        return 0;
    }

    const auto closeMutex = [](HANDLE handle) { if (handle) CloseHandle(handle); };
    std::unique_ptr<void, decltype(closeMutex)> singletonGuard(singletonMutex, closeMutex);

    try
    {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        App app;
        return app.Run(instance);
    }
    catch (const winrt::hresult_error& e)
    {
        Log(std::wstring(L"Startup failed: ") + e.message().c_str());
        MessageBoxW(nullptr, e.message().c_str(), L"FocusGlass startup error", MB_ICONERROR | MB_OK);
        return 1;
    }
    catch (const std::exception& e)
    {
        const auto message = winrt::to_hstring(e.what());
        Log(std::wstring(L"Startup failed: ") + message.c_str());
        MessageBoxW(nullptr, message.c_str(), L"FocusGlass startup error", MB_ICONERROR | MB_OK);
        return 1;
    }
    catch (...)
    {
        Log(L"Startup failed with an unknown error.");
        MessageBoxW(nullptr, L"FocusGlass could not start. See the log in %LOCALAPPDATA%\\FocusGlass.",
            L"FocusGlass startup error", MB_ICONERROR | MB_OK);
        return 1;
    }
}
