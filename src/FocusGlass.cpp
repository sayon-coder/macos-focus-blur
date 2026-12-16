#include <windows.h>
#include <windowsx.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "BuildInfo.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include "GpuCompositor.h"
#include "WindowGeometry.h"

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
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <stdexcept>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace
{
    namespace wgc = winrt::Windows::Graphics::Capture;
    namespace wdx = winrt::Windows::Graphics::DirectX;
    namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

    constexpr wchar_t kAppClass[] = L"FocusGlass.HiddenHost";
    constexpr wchar_t kOverlayClass[] = L"FocusGlass.DesktopOverlay";
    constexpr wchar_t kSettingsClass[] = L"FocusGlass.SettingsWindow";
    constexpr UINT kTrayMessage = WM_APP + 10;
    constexpr UINT kNewFrameMessage = WM_APP + 11;
    constexpr UINT kRefreshMaskMessage = WM_APP + 12;
    constexpr UINT kErrorMessage = WM_APP + 13;
    constexpr UINT kUpdateReadyMessage = WM_APP + 14;
    constexpr UINT_PTR kCaptureRestartTimerId = 0xF061;
    constexpr UINT_PTR kUpdateCheckTimerId = 0xF062;
    constexpr UINT_PTR kIdleGraphicsReleaseTimerId = 0xF063;
    constexpr UINT_PTR kIdleLayoutPollTimerId = 0xF064;
    constexpr UINT kCaptureRestartDelayMs = 1800;
    constexpr UINT kIdleGraphicsReleaseDelayMs = 900;
    constexpr UINT kIdleLayoutPollIntervalMs = 500;
    constexpr UINT kUpdateCheckInitialDelayMs = 20000;
    constexpr UINT kUpdateCheckIntervalMs = 6U * 60U * 60U * 1000U;
    constexpr UINT kHotkeyToggle = 1;
    constexpr UINT kHotkeyExit = 2;
    constexpr UINT kHotkeyIncreaseBlur = 3;
    constexpr UINT kHotkeyDecreaseBlur = 4;
    constexpr UINT kHotkeyToggleBlurMode = 5;
    constexpr UINT kHotkeyToggleAppearance = 6;
    constexpr UINT kMenuToggle = 1001;
    constexpr UINT kMenuExit = 1002;
    constexpr UINT kMenuIncreaseBlur = 1003;
    constexpr UINT kMenuDecreaseBlur = 1004;
    constexpr UINT kMenuStartup = 1005;
    constexpr UINT kMenuCheckUpdates = 1006;
    constexpr UINT kMenuInstallUpdate = 1007;
    constexpr UINT kMenuModeFullDesktop = 1008;
    constexpr UINT kMenuModeOverlapOnly = 1009;
    constexpr UINT kMenuSettings = 1010;
    constexpr UINT kMenuProfileResponsive = 1011;
    constexpr UINT kMenuProfileBalanced = 1012;
    constexpr UINT kMenuProfileBatterySaver = 1013;
    constexpr UINT kMenuAppearanceAuto = 1020;
    constexpr UINT kMenuAppearanceWindows = 1021;
    constexpr UINT kMenuAppearanceSequoia = 1022;
    constexpr UINT kMenuAppearanceTahoe = 1023;
    constexpr UINT kMenuAppearanceGoldenGate = 1024;
    constexpr UINT kMenuAppearanceLeopard = 1025;
    constexpr UINT kWdaExcludeFromCapture = 0x00000011;
    constexpr int kTopSafeAreaPx = 30;       // Legacy top-bar fallback when no WacOS shell is detected.
    constexpr int kMinBlurLevel = 1;
    constexpr int kMaxBlurLevel = 5;
    constexpr int kInitialBlurLevel = 1;
    constexpr size_t kMaxOverlapRegions = 128;

    enum class BlurMode : DWORD
    {
        FullDesktop = 0,
        OverlapOnly = 1
    };

    enum class PerformanceProfile : DWORD
    {
        Responsive = 0,
        Balanced = 1,
        BatterySaver = 2
    };

    enum class AppearanceProfile : DWORD
    {
        Auto = 0,
        Windows11 = 1,
        MacOSSequoia = 2,
        MacOSTahoe = 3,
        MacOSGoldenGate = 4,
        MacOSLeopard = 5
    };

    enum class ResolvedAppearance : DWORD
    {
        Windows11 = 0,
        Sequoia = 1,
        Tahoe = 2,
        GoldenGate = 3,
        Leopard = 4
    };

    struct WacOSThemeState
    {
        bool settingsFound{};
        ResolvedAppearance appearance{ ResolvedAppearance::Sequoia };
    };

    WacOSThemeState ReadWacOSThemeState() noexcept
    {
        try
        {
            wchar_t appData[32768]{};
            const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, ARRAYSIZE(appData));
            if (length == 0 || length >= ARRAYSIZE(appData))
                return {};

            std::filesystem::path settingsPath(std::wstring(appData, length));
            settingsPath /= L"Shell";
            settingsPath /= L"ajustes.txt";

            std::ifstream input(settingsPath, std::ios::binary);
            if (!input)
                return {};

            WacOSThemeState state{};
            state.settingsFound = true;
            bool liquidGlass = false;
            bool goldenGate = false;
            bool leopard = false;
            std::string line;
            bool firstLine = true;

            while (std::getline(input, line))
            {
                if (firstLine && line.size() >= 3 &&
                    static_cast<unsigned char>(line[0]) == 0xEF &&
                    static_cast<unsigned char>(line[1]) == 0xBB &&
                    static_cast<unsigned char>(line[2]) == 0xBF)
                    line.erase(0, 3);
                firstLine = false;

                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                const size_t separator = line.find('=');
                if (separator == std::string::npos)
                    continue;

                std::string key = line.substr(0, separator);
                std::string value = line.substr(separator + 1);
                const auto trim = [](std::string& value)
                {
                    const size_t first = value.find_first_not_of(" \t");
                    if (first == std::string::npos)
                    {
                        value.clear();
                        return;
                    }
                    const size_t last = value.find_last_not_of(" \t");
                    value = value.substr(first, last - first + 1);
                };
                trim(key);
                trim(value);
                const bool enabled = !value.empty() && value.front() == '1';

                if (key == "liquid_glass") liquidGlass = enabled;
                else if (key == "golden_gate") goldenGate = enabled;
                else if (key == "leopard") leopard = enabled;
            }

            // Match WacOS's own precedence: Leopard only when Liquid Glass is
            // off, Golden Gate when both Liquid Glass and Golden Gate are on.
            if (leopard && !liquidGlass)
                state.appearance = ResolvedAppearance::Leopard;
            else if (liquidGlass && goldenGate)
                state.appearance = ResolvedAppearance::GoldenGate;
            else if (liquidGlass)
                state.appearance = ResolvedAppearance::Tahoe;
            else
                state.appearance = ResolvedAppearance::Sequoia;
            return state;
        }
        catch (...)
        {
            return {};
        }
    }

    AppearanceProfile LoadAppearanceProfile() noexcept
    {
        DWORD stored = static_cast<DWORD>(AppearanceProfile::Auto);
        DWORD size = sizeof(stored);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\FocusGlass", L"AppearanceProfile",
            RRF_RT_REG_DWORD, nullptr, &stored, &size) == ERROR_SUCCESS &&
            stored <= static_cast<DWORD>(AppearanceProfile::MacOSLeopard))
            return static_cast<AppearanceProfile>(stored);
        return AppearanceProfile::Auto;
    }

    bool SaveAppearanceProfile(AppearanceProfile profile) noexcept
    {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\FocusGlass", 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
            return false;

        const DWORD stored = static_cast<DWORD>(profile);
        const LONG result = RegSetValueExW(key, L"AppearanceProfile", 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&stored), sizeof(stored));
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    }

    ResolvedAppearance ResolveAppearance(AppearanceProfile profile, const WacOSThemeState& wacos) noexcept
    {
        switch (profile)
        {
        case AppearanceProfile::Windows11: return ResolvedAppearance::Windows11;
        case AppearanceProfile::MacOSSequoia: return ResolvedAppearance::Sequoia;
        case AppearanceProfile::MacOSTahoe: return ResolvedAppearance::Tahoe;
        case AppearanceProfile::MacOSGoldenGate: return ResolvedAppearance::GoldenGate;
        case AppearanceProfile::MacOSLeopard: return ResolvedAppearance::Leopard;
        case AppearanceProfile::Auto:
        default:
            return wacos.settingsFound ? wacos.appearance : ResolvedAppearance::Windows11;
        }
    }

    const wchar_t* GetAppearanceProfileName(AppearanceProfile profile) noexcept
    {
        switch (profile)
        {
        case AppearanceProfile::Windows11: return L"Windows 11";
        case AppearanceProfile::MacOSSequoia: return L"macOS Sequoia";
        case AppearanceProfile::MacOSTahoe: return L"macOS Tahoe";
        case AppearanceProfile::MacOSGoldenGate: return L"macOS Golden Gate";
        case AppearanceProfile::MacOSLeopard: return L"Mac OS X Leopard";
        case AppearanceProfile::Auto:
        default: return L"Auto (follow WacOS)";
        }
    }

    const wchar_t* GetResolvedAppearanceName(ResolvedAppearance appearance) noexcept
    {
        switch (appearance)
        {
        case ResolvedAppearance::Sequoia: return L"macOS Sequoia";
        case ResolvedAppearance::Tahoe: return L"macOS Tahoe";
        case ResolvedAppearance::GoldenGate: return L"macOS Golden Gate";
        case ResolvedAppearance::Leopard: return L"Mac OS X Leopard";
        case ResolvedAppearance::Windows11:
        default: return L"Windows 11";
        }
    }

    focusglass::GlassTuning GetGlassTuning(ResolvedAppearance appearance) noexcept
    {
        focusglass::GlassTuning tuning{};
        switch (appearance)
        {
        case ResolvedAppearance::Tahoe:
            tuning.saturation = 1.28f;
            tuning.tintStrength = 0.045f;
            tuning.cornerRadius = 18.0f;
            tuning.tint = { 0.70f, 0.78f, 0.88f, 1.0f };
            break;
        case ResolvedAppearance::GoldenGate:
            tuning.saturation = 1.34f;
            tuning.tintStrength = 0.055f;
            tuning.cornerRadius = 20.0f;
            tuning.tint = { 0.84f, 0.78f, 0.70f, 1.0f };
            break;
        case ResolvedAppearance::Leopard:
            tuning.saturation = 1.02f;
            tuning.tintStrength = 0.025f;
            tuning.cornerRadius = 8.0f;
            tuning.tint = { 0.64f, 0.76f, 0.94f, 1.0f };
            break;
        case ResolvedAppearance::Sequoia:
            tuning.saturation = 1.07f;
            tuning.tintStrength = 0.012f;
            tuning.cornerRadius = 12.0f;
            tuning.tint = { 0.78f, 0.83f, 0.90f, 1.0f };
            break;
        case ResolvedAppearance::Windows11:
        default:
            tuning.saturation = 1.0f;
            tuning.tintStrength = 0.0f;
            tuning.cornerRadius = 10.0f;
            tuning.tint = { 1.0f, 1.0f, 1.0f, 1.0f };
            break;
        }
        return tuning;
    }

    constexpr UINT GetFrameIntervalMs(PerformanceProfile profile) noexcept
    {
        switch (profile)
        {
        case PerformanceProfile::Responsive: return 0;
        case PerformanceProfile::Balanced: return 33;
        case PerformanceProfile::BatterySaver: return 50;
        default: return 33;
        }
    }

    const wchar_t* GetPerformanceProfileName(PerformanceProfile profile) noexcept
    {
        switch (profile)
        {
        case PerformanceProfile::Responsive: return L"Responsive";
        case PerformanceProfile::Balanced: return L"Balanced";
        case PerformanceProfile::BatterySaver: return L"Battery saver";
        default: return L"Balanced";
        }
    }

    const wchar_t* GetPerformanceProfileDescription(PerformanceProfile profile) noexcept
    {
        switch (profile)
        {
        case PerformanceProfile::Responsive: return L"Display refresh rate";
        case PerformanceProfile::Balanced: return L"Up to 30 FPS";
        case PerformanceProfile::BatterySaver: return L"Up to 20 FPS";
        default: return L"Up to 30 FPS";
        }
    }

    BlurMode LoadBlurMode() noexcept
    {
        // New installations default to overlap-only. An explicitly saved mode
        // continues to take precedence, including FullDesktop.
        DWORD storedMode = static_cast<DWORD>(BlurMode::OverlapOnly);
        DWORD size = sizeof(storedMode);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\FocusGlass", L"BlurMode",
            RRF_RT_REG_DWORD, nullptr, &storedMode, &size) == ERROR_SUCCESS)
        {
            if (storedMode == static_cast<DWORD>(BlurMode::FullDesktop))
                return BlurMode::FullDesktop;
            if (storedMode == static_cast<DWORD>(BlurMode::OverlapOnly))
                return BlurMode::OverlapOnly;
        }
        return BlurMode::OverlapOnly;
    }

    bool SaveBlurMode(BlurMode mode) noexcept
    {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\FocusGlass", 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
            return false;

        const DWORD storedMode = static_cast<DWORD>(mode);
        const LONG result = RegSetValueExW(key, L"BlurMode", 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&storedMode), sizeof(storedMode));
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    }

    PerformanceProfile LoadPerformanceProfile() noexcept
    {
        DWORD storedProfile = static_cast<DWORD>(PerformanceProfile::Balanced);
        DWORD size = sizeof(storedProfile);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\FocusGlass", L"PerformanceProfile",
            RRF_RT_REG_DWORD, nullptr, &storedProfile, &size) == ERROR_SUCCESS &&
            storedProfile <= static_cast<DWORD>(PerformanceProfile::BatterySaver))
        {
            return static_cast<PerformanceProfile>(storedProfile);
        }
        return PerformanceProfile::Balanced;
    }

    bool SavePerformanceProfile(PerformanceProfile profile) noexcept
    {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\FocusGlass", 0, nullptr,
            REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
            return false;

        const DWORD storedProfile = static_cast<DWORD>(profile);
        const LONG result = RegSetValueExW(key, L"PerformanceProfile", 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&storedProfile), sizeof(storedProfile));
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    }

    HWND g_hostWindow = nullptr;
    HWND g_overlayWindow = nullptr;
    std::atomic<bool> g_refreshMessagePending{ false };
    std::mutex g_logMutex;
    UINT g_wacosThemeChangedMessage{};

    constexpr wchar_t kLatestReleaseApiUrl[] =
        L"https://api.github.com/repos/sayon-coder/macos-focus-blur/releases/latest";
    constexpr wchar_t kReleaseAssetPrefix[] =
        L"https://github.com/sayon-coder/macos-focus-blur/releases/download/";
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

    bool IsWinGetManagedInstall() noexcept
    {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\FocusGlass", 0,
            KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
            return false;

        wchar_t provider[32]{};
        DWORD type = 0;
        DWORD size = sizeof(provider);
        const LONG result = RegQueryValueExW(key, L"UpdateProvider", nullptr,
            &type, reinterpret_cast<LPBYTE>(provider), &size);
        RegCloseKey(key);

        return result == ERROR_SUCCESS && type == REG_SZ &&
            _wcsicmp(provider, L"winget") == 0;
    }

    void Log(const std::wstring& message)
    {
        try
        {
            std::lock_guard<std::mutex> lock(g_logMutex);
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


    std::vector<std::uint8_t> HttpGetBytes(const std::wstring& url,
        const wchar_t* acceptHeader)
    {
        URL_COMPONENTS parts{ sizeof(parts) };
        parts.dwSchemeLength = static_cast<DWORD>(-1);
        parts.dwHostNameLength = static_cast<DWORD>(-1);
        parts.dwUrlPathLength = static_cast<DWORD>(-1);
        parts.dwExtraInfoLength = static_cast<DWORD>(-1);

        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) ||
            parts.nScheme != INTERNET_SCHEME_HTTPS)
            throw std::runtime_error("The update URL is invalid or is not HTTPS.");

        const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring objectName(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength)
            objectName.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

        HINTERNET session = WinHttpOpen(L"FocusGlass-Updater/1.0",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session)
            throw std::runtime_error("WinHTTP could not initialize the update connection.");

        HINTERNET connection = nullptr;
        HINTERNET request = nullptr;
        try
        {
            WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
            connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
            if (!connection)
                throw std::runtime_error("WinHTTP could not connect to the update server.");

            const DWORD flags = WINHTTP_FLAG_SECURE;
            request = WinHttpOpenRequest(connection, L"GET", objectName.c_str(),
                nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (!request)
                throw std::runtime_error("WinHTTP could not create the update request.");

            if (!WinHttpAddRequestHeaders(request, acceptHeader,
                static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD))
                throw std::runtime_error("Could not configure the update request headers.");

            if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
                !WinHttpReceiveResponse(request, nullptr))
                throw std::runtime_error("The update server request failed.");

            DWORD status = 0;
            DWORD statusSize = sizeof(status);
            if (!WinHttpQueryHeaders(request,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                WINHTTP_NO_HEADER_INDEX) || status != 200)
                throw std::runtime_error("The update server returned HTTP status " +
                    std::to_string(status) + ".");

            std::vector<std::uint8_t> bytes;
            for (;;)
            {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available))
                    throw std::runtime_error("Could not read the update response.");

                if (available == 0)
                    break;

                if (bytes.size() + available > 128ULL * 1024ULL * 1024ULL)
                    throw std::runtime_error("The update download exceeded the 128 MB safety limit.");

                const size_t oldSize = bytes.size();
                bytes.resize(oldSize + available);
                DWORD received = 0;
                if (!WinHttpReadData(request, bytes.data() + oldSize, available, &received))
                    throw std::runtime_error("The update download was interrupted.");
                bytes.resize(oldSize + received);
                if (received == 0)
                    break;
            }

            WinHttpCloseHandle(request);
            WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            return bytes;
        }
        catch (...)
        {
            if (request) WinHttpCloseHandle(request);
            if (connection) WinHttpCloseHandle(connection);
            WinHttpCloseHandle(session);
            throw;
        }
    }


    std::wstring FindJsonStringField(const std::wstring& json,
        const std::wstring& key, size_t searchFrom = 0)
    {
        const std::wstring property = L"\"" + key + L"\"";
        size_t position = json.find(property, searchFrom);
        if (position == std::wstring::npos)
            return {};

        position = json.find(L':', position + property.size());
        if (position == std::wstring::npos)
            return {};
        ++position;

        while (position < json.size() && iswspace(json[position]))
            ++position;
        if (position >= json.size() || json[position] != L'"')
            return {};
        ++position;

        std::wstring value;
        while (position < json.size())
        {
            const wchar_t ch = json[position++];
            if (ch == L'"')
                return value;

            if (ch == L'\\')
            {
                if (position >= json.size())
                    return {};
                const wchar_t escaped = json[position++];
                switch (escaped)
                {
                case L'"': value.push_back(L'"'); break;
                case L'\\': value.push_back(L'\\'); break;
                case L'/': value.push_back(L'/'); break;
                case L'b': value.push_back(L'\b'); break;
                case L'f': value.push_back(L'\f'); break;
                case L'n': value.push_back(L'\n'); break;
                case L'r': value.push_back(L'\r'); break;
                case L't': value.push_back(L'\t'); break;
                default: return {};
                }
            }
            else
            {
                value.push_back(ch);
            }
        }
        return {};
    }

    std::wstring FindReleaseExecutableAsset(const std::wstring& json,
        std::wstring& digest)
    {
        const size_t assetsProperty = json.find(L"\"assets\"");
        if (assetsProperty == std::wstring::npos)
            return {};

        const size_t arrayStart = json.find(L'[', assetsProperty);
        if (arrayStart == std::wstring::npos)
            return {};

        size_t position = arrayStart + 1;
        while (position < json.size())
        {
            while (position < json.size() &&
                (iswspace(json[position]) || json[position] == L','))
                ++position;

            if (position >= json.size() || json[position] == L']')
                break;
            if (json[position] != L'{')
                return {};

            const size_t objectStart = position;
            int depth = 0;
            bool inString = false;
            bool escaped = false;
            for (; position < json.size(); ++position)
            {
                const wchar_t ch = json[position];
                if (inString)
                {
                    if (escaped)
                        escaped = false;
                    else if (ch == L'\\')
                        escaped = true;
                    else if (ch == L'"')
                        inString = false;
                    continue;
                }

                if (ch == L'"')
                    inString = true;
                else if (ch == L'{')
                    ++depth;
                else if (ch == L'}')
                {
                    --depth;
                    if (depth == 0)
                    {
                        ++position;
                        break;
                    }
                }
            }

            if (depth != 0)
                return {};

            const std::wstring asset = json.substr(objectStart, position - objectStart);
            if (FindJsonStringField(asset, L"name") == L"FocusGlass.exe")
            {
                digest = FindJsonStringField(asset, L"digest");
                return FindJsonStringField(asset, L"browser_download_url");
            }
        }
        return {};
    }

    std::wstring Utf8ToWide(const std::vector<std::uint8_t>& bytes)
    {
        if (bytes.empty())
            return {};

        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<int>(bytes.size()), nullptr, 0);
        if (length <= 0)
            throw std::runtime_error("The update metadata was not valid UTF-8.");

        std::wstring result(static_cast<size_t>(length), L'\0');
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<int>(bytes.size()), result.data(), length))
            throw std::runtime_error("Could not decode the update metadata.");
        return result;
    }

    std::wstring Sha256Hex(const std::vector<std::uint8_t>& bytes)
    {
        BCRYPT_ALG_HANDLE algorithm = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        std::vector<UCHAR> hashObject;
        std::vector<UCHAR> digest;

        auto cleanup = [&]()
        {
            if (hash) BCryptDestroyHash(hash);
            if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        };

        try
        {
            if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
                throw std::runtime_error("Windows could not initialize SHA-256 verification.");

            DWORD objectLength = 0;
            DWORD digestLength = 0;
            DWORD returned = 0;
            if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                reinterpret_cast<PUCHAR>(&objectLength), sizeof(objectLength), &returned, 0) < 0 ||
                BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH,
                reinterpret_cast<PUCHAR>(&digestLength), sizeof(digestLength), &returned, 0) < 0)
                throw std::runtime_error("Could not read SHA-256 provider properties.");

            hashObject.resize(objectLength);
            digest.resize(digestLength);
            if (BCryptCreateHash(algorithm, &hash, hashObject.data(), objectLength,
                nullptr, 0, 0) < 0)
                throw std::runtime_error("Could not create the SHA-256 verification context.");

            size_t offset = 0;
            while (offset < bytes.size())
            {
                const ULONG chunk = static_cast<ULONG>(
                    std::min<size_t>(bytes.size() - offset, 1024U * 1024U));
                if (BCryptHashData(hash,
                    const_cast<PUCHAR>(bytes.data() + offset), chunk, 0) < 0)
                    throw std::runtime_error("Could not calculate the update checksum.");
                offset += chunk;
            }

            if (BCryptFinishHash(hash, digest.data(), digestLength, 0) < 0)
                throw std::runtime_error("Could not finish the update checksum.");

            static constexpr wchar_t digits[] = L"0123456789abcdef";
            std::wstring result;
            result.reserve(digest.size() * 2);
            for (UCHAR value : digest)
            {
                result.push_back(digits[(value >> 4) & 0x0F]);
                result.push_back(digits[value & 0x0F]);
            }
            cleanup();
            return result;
        }
        catch (...)
        {
            cleanup();
            throw;
        }
    }

    std::filesystem::path UpdateDirectory()
    {
        return LogPath().parent_path() / L"Updates";
    }

    std::filesystem::path StagedUpdatePath()
    {
        return UpdateDirectory() / L"FocusGlass.update.exe";
    }

    std::filesystem::path UpdateMarkerPath()
    {
        return UpdateDirectory() / L"pending-build.txt";
    }

    std::string ToAsciiString(const std::wstring& value)
    {
        std::string result;
        result.reserve(value.size());
        for (wchar_t character : value)
        {
            if (character < 0 || character > 0x7F)
                throw std::runtime_error("The release tag contains a non-ASCII character.");
            result.push_back(static_cast<char>(character));
        }
        return result;
    }

    struct UpdateCheckResult
    {
        bool available{ false };
        std::wstring tag;
    };

    UpdateCheckResult CheckAndStageUpdate()
    {
        const auto releaseBytes = HttpGetBytes(kLatestReleaseApiUrl,
            L"Accept: application/vnd.github+json\r\n");
        const std::wstring releaseJson = Utf8ToWide(releaseBytes);
        const std::wstring latestTag = FindJsonStringField(releaseJson, L"tag_name");
        if (latestTag.empty() || latestTag.rfind(L"build-", 0) != 0)
            throw std::runtime_error("The latest GitHub release does not have a recognized FocusGlass build tag.");

        if (latestTag == FOCUSGLASS_BUILD_TAG)
            return {};

        std::wstring expectedDigest;
        const std::wstring downloadUrl = FindReleaseExecutableAsset(releaseJson, expectedDigest);

        if (downloadUrl.empty() ||
            downloadUrl.rfind(kReleaseAssetPrefix, 0) != 0 ||
            expectedDigest.rfind(L"sha256:", 0) != 0 ||
            expectedDigest.size() != 71)
            throw std::runtime_error("The latest release is missing a trusted executable asset or SHA-256 digest.");

        const auto updateDir = UpdateDirectory();
        std::filesystem::create_directories(updateDir);
        const auto stagedPath = StagedUpdatePath();
        const auto markerPath = UpdateMarkerPath();
        const std::string tagBytes = ToAsciiString(latestTag);

        std::string stagedTag;
        {
            std::ifstream marker(markerPath, std::ios::binary);
            if (marker)
                std::getline(marker, stagedTag);
        }

        if (stagedTag == tagBytes && std::filesystem::exists(stagedPath))
            return { true, latestTag };

        const auto exeBytes = HttpGetBytes(downloadUrl,
            L"Accept: application/octet-stream\r\n");
        if (exeBytes.empty())
            throw std::runtime_error("The update server returned an empty executable.");

        std::wstring expectedHex = expectedDigest.substr(7);
        std::transform(expectedHex.begin(), expectedHex.end(), expectedHex.begin(), towlower);
        const std::wstring actualHex = Sha256Hex(exeBytes);
        if (actualHex != expectedHex)
            throw std::runtime_error("The downloaded executable failed SHA-256 verification. It was not installed.");

        const auto temporaryPath = std::filesystem::path(stagedPath.wstring() + L".download");
        {
            std::ofstream output(temporaryPath, std::ios::binary | std::ios::trunc);
            if (!output)
                throw std::runtime_error("Could not create the temporary update file.");
            output.write(reinterpret_cast<const char*>(exeBytes.data()),
                static_cast<std::streamsize>(exeBytes.size()));
            if (!output)
                throw std::runtime_error("Could not write the downloaded update.");
        }

        if (!MoveFileExW(temporaryPath.c_str(), stagedPath.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            const DWORD error = GetLastError();
            DeleteFileW(temporaryPath.c_str());
            throw std::runtime_error("Could not stage the update (Windows error " +
                std::to_string(error) + ").");
        }

        {
            std::ofstream marker(markerPath, std::ios::binary | std::ios::trunc);
            if (!marker)
                throw std::runtime_error("Could not record the staged update version.");
            marker.write(tagBytes.data(), static_cast<std::streamsize>(tagBytes.size()));
        }

        Log(L"Downloaded and SHA-256-verified FocusGlass update " + latestTag + L".");
        return { true, latestTag };
    }

    std::wstring QuoteCommandLineArgument(const std::wstring& value)
    {
        std::wstring quoted = L"\"";
        size_t backslashes = 0;
        for (wchar_t ch : value)
        {
            if (ch == L'\\')
            {
                ++backslashes;
                continue;
            }
            if (ch == L'"')
            {
                quoted.append(backslashes * 2 + 1, L'\\');
                quoted.push_back(L'"');
                backslashes = 0;
                continue;
            }
            quoted.append(backslashes, L'\\');
            backslashes = 0;
            quoted.push_back(ch);
        }
        quoted.append(backslashes * 2, L'\\');
        quoted.push_back(L'"');
        return quoted;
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
        bool transientForeground{};
        std::vector<RECT> clearRegions;
        std::vector<RECT> blurRegions;
    };


    bool IsWacOSShellSurface(HWND hwnd) noexcept
    {
        if (!hwnd)
            return false;

        wchar_t className[128]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));
        constexpr const wchar_t* kWacOSClasses[] = {
            L"ShellDock", L"ShellBarraDeMenus", L"ShellBarraVidro",
            L"ShellCentral", L"ShellCentralFundo", L"ShellCentralVeu",
            L"ShellCentralGaleria", L"ShellCentralGaleriaFundo",
            L"ShellSpotlight", L"ShellSpotlightFundo",
            L"ShellNotificacoes", L"ShellNotificacoesFundo",
            L"ShellNotificacoesVeu", L"ShellBanner",
            L"ShellIlha", L"ShellIlhaFundo", L"ShellIlhaArrasto",
            L"ShellDockArrasto", L"WacOSDockPrevia",
            L"MenuTahoePopup", L"MenuTestePopup", L"ShellMenuMac",
            L"ShellDonoDosMenus", L"ShellMesaDono"
        };
        for (const wchar_t* candidate : kWacOSClasses)
        {
            if (wcscmp(className, candidate) == 0)
                return true;
        }
        return false;
    }

    bool IsWacOSMenuBarSurface(HWND hwnd) noexcept
    {
        if (!hwnd)
            return false;
        wchar_t className[128]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));
        return wcscmp(className, L"ShellBarraDeMenus") == 0 ||
            wcscmp(className, L"ShellBarraVidro") == 0;
    }

    struct WacOSSurfaceContext
    {
        std::vector<RECT>* regions{};
        RECT monitorBounds{};
        bool menuBarVisible{};
        bool overflow{};
    };

    BOOL CALLBACK EnumWacOSShellSurfaces(HWND hwnd, LPARAM parameter)
    {
        auto* context = reinterpret_cast<WacOSSurfaceContext*>(parameter);
        if (!context || !context->regions || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
            !IsWacOSShellSurface(hwnd))
            return TRUE;

        if (IsWacOSMenuBarSurface(hwnd))
            context->menuBarVisible = true;

        RECT bounds{};
        RECT clipped{};
        if (!GetVisibleFrameBounds(hwnd, bounds) ||
            !IntersectRect(&clipped, &bounds, &context->monitorBounds))
            return TRUE;
        if (clipped.right <= clipped.left || clipped.bottom <= clipped.top)
            return TRUE;

        if (context->regions->size() >= kMaxOverlapRegions)
        {
            context->overflow = true;
            return FALSE;
        }
        context->regions->push_back(clipped);
        return TRUE;
    }

    bool AppendWacOSShellSurfaces(std::vector<RECT>& regions, const MonitorInfo& monitor)
    {
        WacOSSurfaceContext context{ &regions, monitor.bounds, false, false };
        EnumWindows(EnumWacOSShellSurfaces, reinterpret_cast<LPARAM>(&context));
        return context.menuBarVisible && !context.overflow;
    }

    bool IsTransientForegroundSurface(HWND hwnd) noexcept
    {
        if (!hwnd)
            return false;

        // WacOS popovers and shell surfaces are transient UI, not app windows.
        if (IsWacOSShellSurface(hwnd))
            return true;

        // Tool windows and owned windows are transient surfaces (menus, flyouts,
        // utility popups). Their background should be blurred across the display,
        // not only where it geometrically overlaps the popup rectangle.
        const LONG_PTR extendedStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if ((extendedStyle & WS_EX_TOOLWINDOW) != 0 || GetWindow(hwnd, GW_OWNER) != nullptr)
            return true;

        // Windows 11 Quick Settings is hosted by ShellExperienceHost. It may be
        // presented as a normal top-level XAML island rather than an owned popup,
        // so recognize the shell host explicitly.
        DWORD processId = 0;
        GetWindowThreadProcessId(hwnd, &processId);
        if (processId == 0)
            return false;

        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
        if (!process)
            return false;

        std::wstring imagePath(32768, L'\0');
        DWORD pathLength = static_cast<DWORD>(imagePath.size());
        const BOOL queried = QueryFullProcessImageNameW(
            process, 0, imagePath.data(), &pathLength);
        CloseHandle(process);
        if (!queried || pathLength == 0)
            return false;

        imagePath.resize(pathLength);
        const std::wstring executable = std::filesystem::path(imagePath).filename().wstring();

        wchar_t className[128]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));

        // Windows 11 24H2 moved the Quick Settings / Control Center flyout
        // from ShellExperienceHost.exe to ShellHost.exe. On current builds
        // the top-level flyout is exposed as ControlCenterWindow.
        const bool modernQuickSettings =
            _wcsicmp(executable.c_str(), L"ShellHost.exe") == 0 &&
            wcscmp(className, L"ControlCenterWindow") == 0;

        // Earlier Windows 11 builds expose the flyout through the CoreWindow
        // hosted by ShellExperienceHost. Keep the older shell surfaces too.
        const bool legacyShellFlyout =
            _wcsicmp(executable.c_str(), L"ShellExperienceHost.exe") == 0;

        return modernQuickSettings || legacyShellFlyout ||
            _wcsicmp(executable.c_str(), L"StartMenuExperienceHost.exe") == 0 ||
            _wcsicmp(executable.c_str(), L"SearchHost.exe") == 0;
    }

    struct ProtectedSurfaceContext
    {
        std::vector<RECT>* regions{};
        bool wacosMenuBarVisible{};
    };

    BOOL CALLBACK EnumProtectedTransientSurfaces(HWND hwnd, LPARAM parameter)
    {
        auto* context = reinterpret_cast<ProtectedSurfaceContext*>(parameter);
        if (!context || !context->regions || !IsWindowVisible(hwnd) || IsIconic(hwnd) ||
            hwnd == GetDesktopWindow() || hwnd == GetShellWindow() ||
            hwnd == g_hostWindow || hwnd == g_overlayWindow)
            return TRUE;

        wchar_t className[128]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));
        if (wcscmp(className, L"Shell_TrayWnd") == 0 ||
            wcscmp(className, L"Shell_SecondaryTrayWnd") == 0)
            return TRUE; // Taskbars are added by their dedicated mask pass.

        const LONG_PTR extendedStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        const bool utilitySurface =
            (extendedStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) != 0 ||
            GetWindow(hwnd, GW_OWNER) != nullptr;
        const bool wacosSurface = IsWacOSShellSurface(hwnd);
        if (wacosSurface && IsWacOSMenuBarSurface(hwnd))
            context->wacosMenuBarVisible = true;
        if (!utilitySurface && !wacosSurface && !IsTransientForegroundSurface(hwnd))
            return TRUE;

        RECT rect{};
        if (GetVisibleFrameBounds(hwnd, rect) &&
            rect.right > rect.left && rect.bottom > rect.top)
            context->regions->push_back(rect);
        return TRUE;
    }


    bool IsAboveOverlay(HWND overlay, HWND hwnd)
    {
        for (HWND h = GetWindow(overlay, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV))
            if (h == hwnd) return true;
        return false;
    }

    WindowLayout BuildWindowLayout(HWND overlayWindow, HWND foreground, const RECT& foregroundRect,
        const MonitorInfo& monitor, bool wacosEnvironmentDetected)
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
        {
            Log(L"FULL_LAYOUT skipped: foreground window was not in the enumerated candidate list.");
            return layout;
        }

        const size_t activeIndex = static_cast<size_t>(std::distance(windows.begin(), active));
        layout.transientForeground = IsTransientForegroundSurface(foreground);
        bool hasBackground = false;
        for (size_t index = activeIndex + 1; index < windows.size(); ++index)
        {
            if (layout.transientForeground ||
                RectanglesIntersect(foregroundRect, windows[index].bounds))
            {
                hasBackground = true;
                break;
            }
        }

        // A transient flyout (notably Windows 11 Quick Settings) is a small
        // foreground surface over the desktop. Blur all lower-z-order app
        // windows behind it so unrelated window edges do not remain as sharp
        // strips beside the flyout. Normal application windows retain the
        // side-by-side workspace behavior.
        if (!hasBackground)
            return layout;

        layout.shouldBlur = true;
        layout.clearRegions.push_back(IsAboveOverlay(overlayWindow, foreground)
            ? RECT{ -20000, -20000, -19999, -19999 }
            : foregroundRect);

        if (!layout.transientForeground)
        {
            // Preserve independent windows beside a normal active application.
            // For transient surfaces, intentionally do not add these windows
            // to the clear mask: they are part of the blurred desktop backdrop.
            for (size_t index = activeIndex + 1; index < windows.size(); ++index)
            {
                if (!RectanglesIntersect(foregroundRect, windows[index].bounds))
                    layout.clearRegions.push_back(windows[index].bounds);
            }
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

        // WacOS can position its menu bar at the top or bottom. Protect the
        // actual visible shell windows instead of assuming a fixed top strip.
        const bool wacosMenuBarVisible = AppendWacOSShellSurfaces(layout.clearRegions, monitor);
        if (!wacosMenuBarVisible && !wacosEnvironmentDetected)
        {
            layout.clearRegions.push_back(RECT{ monitor.bounds.left, monitor.bounds.top,
                monitor.bounds.right, std::min(monitor.bounds.bottom, monitor.bounds.top + kTopSafeAreaPx) });
        }

        // Fixed-size GPU mask buffers must never silently truncate sharp regions.
        if (layout.clearRegions.size() > kMaxOverlapRegions + 1)
        {
            Log(L"FULL_LAYOUT skipped: clear-region mask exceeded the safe region limit.");
            layout.clearRegions.clear();
            layout.shouldBlur = false;
            return layout;
        }

        return layout;
    }

    WindowLayout BuildOverlapOnlyLayout(const MonitorInfo& monitor, bool wacosEnvironmentDetected)
    {
        WindowLayout layout;
        std::vector<TopLevelWindowRecord> windows;
        TopLevelWindowContext windowContext{ nullptr, &windows };
        EnumWindows(EnumTopLevelApplicationWindows, reinterpret_cast<LPARAM>(&windowContext));

        windows.erase(std::remove_if(windows.begin(), windows.end(),
            [&monitor](TopLevelWindowRecord& window)
            {
                if (IsTransientForegroundSurface(window.hwnd))
                    return true;

                RECT clipped{};
                if (!IntersectRect(&clipped, &window.bounds, &monitor.bounds))
                    return true;
                window.bounds = clipped;
                return false;
            }), windows.end());

        if (windows.size() < 2)
            return layout;

        // EnumWindows returns front-to-back. Track only the actually visible
        // parts of windows already processed. A middle window that is partly
        // obscured must not occlude pixels that are visible from a lower window.
        std::vector<RECT> occupiedVisibleRegions;
        occupiedVisibleRegions.reserve(std::min(windows.size() * 2, kMaxOverlapRegions));
        bool anyOverlap = false;
        bool regionOverflow = false;

        const auto toGeometryRect = [](const RECT& rect) noexcept
        {
            return focusglass::geometry::Rect{
                static_cast<std::int32_t>(rect.left),
                static_cast<std::int32_t>(rect.top),
                static_cast<std::int32_t>(rect.right),
                static_cast<std::int32_t>(rect.bottom)
            };
        };

        const auto toNativeRect = [](const focusglass::geometry::Rect& rect) noexcept
        {
            return RECT{
                static_cast<LONG>(rect.left),
                static_cast<LONG>(rect.top),
                static_cast<LONG>(rect.right),
                static_cast<LONG>(rect.bottom)
            };
        };

        for (const auto& window : windows)
        {
            std::vector<RECT> visibleRegions{ window.bounds };
            bool coveredByVisibleWindowAbove = false;

            for (const RECT& occluder : occupiedVisibleRegions)
            {
                if (RectanglesIntersect(window.bounds, occluder))
                    coveredByVisibleWindowAbove = true;
                if (visibleRegions.empty())
                    break;

                std::vector<RECT> remainingRegions;
                remainingRegions.reserve(std::min(
                    kMaxOverlapRegions, visibleRegions.size() * 2));

                for (const RECT& visible : visibleRegions)
                {
                    const auto subtraction = focusglass::geometry::Subtract(
                        toGeometryRect(visible), toGeometryRect(occluder));
                    for (size_t region = 0; region < subtraction.count; ++region)
                    {
                        remainingRegions.push_back(toNativeRect(subtraction.regions[region]));
                        if (remainingRegions.size() > kMaxOverlapRegions)
                        {
                            regionOverflow = true;
                            break;
                        }
                    }
                    if (regionOverflow)
                        break;
                }

                if (regionOverflow)
                    break;
                visibleRegions.swap(remainingRegions);
            }

            if (regionOverflow)
                break;
            if (visibleRegions.empty())
                continue;

            anyOverlap = anyOverlap || coveredByVisibleWindowAbove;
            auto& destination = coveredByVisibleWindowAbove
                ? layout.blurRegions
                : layout.clearRegions;
            destination.insert(destination.end(), visibleRegions.begin(), visibleRegions.end());
            occupiedVisibleRegions.insert(
                occupiedVisibleRegions.end(), visibleRegions.begin(), visibleRegions.end());

            if (layout.blurRegions.size() > kMaxOverlapRegions ||
                layout.clearRegions.size() > kMaxOverlapRegions ||
                occupiedVisibleRegions.size() > kMaxOverlapRegions)
            {
                regionOverflow = true;
                break;
            }
        }

        if (regionOverflow)
        {
            Log(L"OVERLAP_LAYOUT skipped: visible-window geometry exceeded the safe region limit.");
            layout.blurRegions.clear();
            layout.clearRegions.clear();
            return layout;
        }
        if (!anyOverlap || layout.blurRegions.empty())
            return layout;

        // Keep owned dialogs, utility windows and Windows shell flyouts sharp.
        // A single EnumWindows pass avoids rescanning the desktop once per app window.
        ProtectedSurfaceContext protectedContext{ &layout.clearRegions, false };
        EnumWindows(EnumProtectedTransientSurfaces, reinterpret_cast<LPARAM>(&protectedContext));
        if (layout.clearRegions.size() > kMaxOverlapRegions)
        {
            Log(L"OVERLAP_LAYOUT skipped: protected-surface mask exceeded the safe region limit.");
            layout.blurRegions.clear();
            layout.clearRegions.clear();
            return layout;
        }

        // Preserve the Windows taskbar and secondary taskbars.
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

        // WacOS menu bars can be bottom-docked. Their real window rectangles
        // are already in the protected-surface mask above; do not reserve the
        // top of the screen when the WacOS settings file is present.
        if (!protectedContext.wacosMenuBarVisible && !wacosEnvironmentDetected)
        {
            layout.clearRegions.push_back(RECT{ monitor.bounds.left, monitor.bounds.top,
                monitor.bounds.right, std::min(monitor.bounds.bottom, monitor.bounds.top + kTopSafeAreaPx) });
        }

        if (layout.clearRegions.size() > kMaxOverlapRegions)
        {
            Log(L"OVERLAP_LAYOUT skipped: sharp-region mask exceeded the safe region limit.");
            layout.blurRegions.clear();
            layout.clearRegions.clear();
            return layout;
        }

        layout.shouldBlur = true;
        Log(L"OVERLAP_LAYOUT active: " + std::to_wstring(layout.blurRegions.size()) +
            L" blur regions, " + std::to_wstring(layout.clearRegions.size()) + L" sharp regions.");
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
            m_blurMode = LoadBlurMode();
            m_performanceProfile = LoadPerformanceProfile();
            m_appearanceProfile = LoadAppearanceProfile();
            const WacOSThemeState initialWacOSTheme = ReadWacOSThemeState();
            m_wacosEnvironmentDetected = initialWacOSTheme.settingsFound;
            m_resolvedAppearance = ResolveAppearance(m_appearanceProfile, initialWacOSTheme);
            g_wacosThemeChangedMessage = RegisterWindowMessageW(L"WacOSTemaMudou");
            RegisterHostWindow();
            RegisterOverlayWindow();
            RegisterSettingsWindowClass();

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
            RegisterAppHotKey(m_host, kHotkeyToggleBlurMode, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'M',
                L"Ctrl+Alt+M blur-mode toggle hotkey");
            RegisterAppHotKey(m_host, kHotkeyToggleAppearance, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'V',
                L"Ctrl+Alt+V appearance-profile toggle hotkey");

            m_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_locationHook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_windowStateHook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER,
                nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            m_layoutCacheEnabled = m_foregroundHook && m_locationHook && m_windowStateHook;
            if (!m_layoutCacheEnabled)
                Log(L"One or more window event hooks could not be installed; using per-frame window detection.");

            AddTrayIcon();
            if (IsWinGetManagedInstall())
            {
                Log(L"WinGet-managed installation detected. In-app updates are disabled; use winget upgrade --all.");
            }
            else if (!SetTimer(m_host, kUpdateCheckTimerId, kUpdateCheckInitialDelayMs, nullptr))
            {
                Log(L"Could not schedule the automatic update check.");
            }
            m_enabled = true;
            m_waitingForBlur = false;
            ShowOverlay();
            Log(L"FocusGlass v1.0.0 started. Window tracking is active; GPU capture starts only while a blur target exists.");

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

            if (g_wacosThemeChangedMessage != 0 && message == g_wacosThemeChangedMessage)
            {
                self->RefreshAppearanceFromWacOS();
                return 0;
            }

            switch (message)
            {
            case WM_HOTKEY:
                if (wParam == kHotkeyToggle) self->Toggle();
                else if (wParam == kHotkeyExit) { self->m_exitRequested = true; DestroyWindow(hwnd); }
                else if (wParam == kHotkeyIncreaseBlur) self->AdjustBlur(+1);
                else if (wParam == kHotkeyDecreaseBlur) self->AdjustBlur(-1);
                else if (wParam == kHotkeyToggleBlurMode) self->ToggleBlurMode();
                else if (wParam == kHotkeyToggleAppearance) self->ToggleAppearanceProfile();
                return 0;
            case WM_COMMAND:
                if (LOWORD(wParam) == kMenuToggle) self->Toggle();
                else if (LOWORD(wParam) == kMenuExit) { self->m_exitRequested = true; DestroyWindow(hwnd); }
                else if (LOWORD(wParam) == kMenuIncreaseBlur) self->AdjustBlur(+1);
                else if (LOWORD(wParam) == kMenuDecreaseBlur) self->AdjustBlur(-1);
                else if (LOWORD(wParam) == kMenuModeFullDesktop) self->SetBlurMode(BlurMode::FullDesktop);
                else if (LOWORD(wParam) == kMenuModeOverlapOnly) self->SetBlurMode(BlurMode::OverlapOnly);
                else if (LOWORD(wParam) == kMenuStartup) self->ToggleStartupSetting();
                else if (LOWORD(wParam) == kMenuCheckUpdates) self->StartUpdateCheck();
                else if (LOWORD(wParam) == kMenuInstallUpdate) self->InstallUpdateAndRestart();
                else if (LOWORD(wParam) == kMenuSettings) self->ShowSettingsWindow();
                else if (LOWORD(wParam) == kMenuProfileResponsive)
                    self->SetPerformanceProfile(PerformanceProfile::Responsive);
                else if (LOWORD(wParam) == kMenuProfileBalanced)
                    self->SetPerformanceProfile(PerformanceProfile::Balanced);
                else if (LOWORD(wParam) == kMenuProfileBatterySaver)
                    self->SetPerformanceProfile(PerformanceProfile::BatterySaver);
                else if (LOWORD(wParam) == kMenuAppearanceAuto)
                    self->SetAppearanceProfile(AppearanceProfile::Auto);
                else if (LOWORD(wParam) == kMenuAppearanceWindows)
                    self->SetAppearanceProfile(AppearanceProfile::Windows11);
                else if (LOWORD(wParam) == kMenuAppearanceSequoia)
                    self->SetAppearanceProfile(AppearanceProfile::MacOSSequoia);
                else if (LOWORD(wParam) == kMenuAppearanceTahoe)
                    self->SetAppearanceProfile(AppearanceProfile::MacOSTahoe);
                else if (LOWORD(wParam) == kMenuAppearanceGoldenGate)
                    self->SetAppearanceProfile(AppearanceProfile::MacOSGoldenGate);
                else if (LOWORD(wParam) == kMenuAppearanceLeopard)
                    self->SetAppearanceProfile(AppearanceProfile::MacOSLeopard);
                return 0;
            case kTrayMessage:
                if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) self->ShowTrayMenu();
                else if (lParam == WM_LBUTTONUP) self->Toggle();
                return 0;
            case kUpdateReadyMessage:
            {
                self->m_updateAvailable = true;
                self->InvalidateSettingsWindow();
                std::wstring updateTag;
                {
                    std::lock_guard<std::mutex> lock(self->m_updateStateMutex);
                    updateTag = self->m_pendingUpdateTag;
                }
                self->UpdateTrayTip(L"FocusGlass update ready - install from its menu");
                self->ShowBlurNotification(L"A FocusGlass update is ready to install.");
                const std::wstring prompt =
                    L"A new FocusGlass build is ready (" + updateTag +
                    L").\n\nInstall it now and restart FocusGlass?\n\n"
                    L"The current executable will be backed up before replacement.";
                if (MessageBoxW(hwnd, prompt.c_str(), L"FocusGlass update available",
                    MB_ICONINFORMATION | MB_YESNO | MB_DEFBUTTON1) == IDYES)
                    self->InstallUpdateAndRestart();
                return 0;
            }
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
                self->m_waitingForBlur = false;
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
                if (wParam == kIdleLayoutPollTimerId)
                {
                    if (self->m_enabled && !self->m_layoutCacheEnabled)
                    {
                        self->m_layoutDirty = true;
                        self->m_cachedForegroundWindow = nullptr;
                        self->RenderLatest();
                    }
                    return 0;
                }
                if (wParam == kIdleGraphicsReleaseTimerId)
                {
                    KillTimer(hwnd, kIdleGraphicsReleaseTimerId);
                    self->m_idleReleasePending = false;
                    if (self->m_enabled)
                    {
                        // Recheck the current window stack before releasing the
                        // GPU resources; an overlap may have appeared during the grace period.
                        self->m_layoutDirty = true;
                        self->m_cachedForegroundWindow = nullptr;
                        self->RenderLatest();
                        if (self->m_enabled && self->m_waitingForBlur &&
                            (self->m_capture || self->m_compositor))
                        {
                            self->ReleaseGraphicsResources();
                            Log(L"Idle grace period elapsed. GPU capture and compositor resources released.");
                        }
                    }
                    return 0;
                }
                if (wParam == kUpdateCheckTimerId)
                {
                    SetTimer(hwnd, kUpdateCheckTimerId, kUpdateCheckIntervalMs, nullptr);
                    self->StartUpdateCheck();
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

        static HICON CreateFocusGlassTrayIcon()
        {
            constexpr int size = 32;
            HDC screen = GetDC(nullptr);
            if (!screen)
                return nullptr;

            HDC colorDc = CreateCompatibleDC(screen);
            HBITMAP colorBitmap = CreateCompatibleBitmap(screen, size, size);
            HDC maskDc = CreateCompatibleDC(screen);
            HBITMAP maskBitmap = CreateBitmap(size, size, 1, 1, nullptr);
            if (!colorDc || !colorBitmap || !maskDc || !maskBitmap)
            {
                if (colorBitmap) DeleteObject(colorBitmap);
                if (maskBitmap) DeleteObject(maskBitmap);
                if (colorDc) DeleteDC(colorDc);
                if (maskDc) DeleteDC(maskDc);
                ReleaseDC(nullptr, screen);
                return nullptr;
            }

            HGDIOBJ oldColorBitmap = SelectObject(colorDc, colorBitmap);
            HGDIOBJ oldMaskBitmap = SelectObject(maskDc, maskBitmap);

            RECT full{ 0, 0, size, size };
            HBRUSH background = CreateSolidBrush(RGB(14, 25, 38));
            FillRect(colorDc, &full, background);
            DeleteObject(background);

            HBRUSH iconFill = CreateSolidBrush(RGB(20, 48, 68));
            HPEN iconBorder = CreatePen(PS_SOLID, 2, RGB(88, 205, 238));
            HGDIOBJ oldBrush = SelectObject(colorDc, iconFill);
            HGDIOBJ oldPen = SelectObject(colorDc, iconBorder);
            RoundRect(colorDc, 2, 2, 30, 30, 9, 9);

            // Two offset translucent-looking panes form a compact glass mark.
            HBRUSH paneFill = CreateSolidBrush(RGB(35, 90, 120));
            HPEN panePen = CreatePen(PS_SOLID, 1, RGB(174, 232, 248));
            SelectObject(colorDc, paneFill);
            SelectObject(colorDc, panePen);
            RoundRect(colorDc, 8, 9, 21, 24, 4, 4);
            RoundRect(colorDc, 14, 6, 25, 20, 4, 4);

            SelectObject(colorDc, oldBrush);
            SelectObject(colorDc, oldPen);
            DeleteObject(paneFill);
            DeleteObject(panePen);
            DeleteObject(iconFill);
            DeleteObject(iconBorder);

            // The monochrome mask keeps the outside of the rounded icon transparent.
            HBRUSH maskWhite = CreateSolidBrush(RGB(255, 255, 255));
            HBRUSH maskBlack = CreateSolidBrush(RGB(0, 0, 0));
            HPEN maskPen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
            FillRect(maskDc, &full, maskWhite);
            oldBrush = SelectObject(maskDc, maskBlack);
            oldPen = SelectObject(maskDc, maskPen);
            RoundRect(maskDc, 2, 2, 30, 30, 9, 9);
            SelectObject(maskDc, oldBrush);
            SelectObject(maskDc, oldPen);
            DeleteObject(maskWhite);
            DeleteObject(maskBlack);
            DeleteObject(maskPen);

            ICONINFO iconInfo{};
            iconInfo.fIcon = TRUE;
            iconInfo.hbmColor = colorBitmap;
            iconInfo.hbmMask = maskBitmap;
            HICON icon = CreateIconIndirect(&iconInfo);

            SelectObject(colorDc, oldColorBitmap);
            SelectObject(maskDc, oldMaskBitmap);
            DeleteObject(colorBitmap);
            DeleteObject(maskBitmap);
            DeleteDC(colorDc);
            DeleteDC(maskDc);
            ReleaseDC(nullptr, screen);
            return icon;
        }

        void RegisterSettingsWindowClass()
        {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = SettingsWndProc;
            wc.hInstance = m_instance;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kSettingsClass;
            if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
                throw std::runtime_error("Could not register the FocusGlass settings window class.");
        }

        void AddTrayIcon()
        {
            m_tray = {};
            m_tray.cbSize = sizeof(m_tray);
            m_tray.hWnd = m_host;
            m_tray.uID = 1;
            m_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
            m_tray.uCallbackMessage = kTrayMessage;
            m_ownedTrayIcon = CreateFocusGlassTrayIcon();
            m_tray.hIcon = m_ownedTrayIcon ? m_ownedTrayIcon : LoadIconW(nullptr, IDI_APPLICATION);
            wcscpy_s(m_tray.szTip, L"FocusGlass - ready (Ctrl+Alt+B to pause)");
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

            HMENU appearanceMenu = CreatePopupMenu();
            if (appearanceMenu)
            {
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::Auto ? MF_CHECKED : 0),
                    kMenuAppearanceAuto, L"Auto (follow WacOS)");
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::Windows11 ? MF_CHECKED : 0),
                    kMenuAppearanceWindows, L"Windows 11");
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::MacOSSequoia ? MF_CHECKED : 0),
                    kMenuAppearanceSequoia, L"macOS Sequoia");
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::MacOSTahoe ? MF_CHECKED : 0),
                    kMenuAppearanceTahoe, L"macOS Tahoe (Liquid Glass)");
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::MacOSGoldenGate ? MF_CHECKED : 0),
                    kMenuAppearanceGoldenGate, L"macOS Golden Gate (Liquid Glass)");
                AppendMenuW(appearanceMenu, MF_STRING |
                    (m_appearanceProfile == AppearanceProfile::MacOSLeopard ? MF_CHECKED : 0),
                    kMenuAppearanceLeopard, L"Mac OS X Leopard (Aqua)");
                AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(appearanceMenu),
                    L"Appearance (Ctrl+Alt+V toggles Auto / Windows 11)");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }

            HMENU blurModeMenu = CreatePopupMenu();
            if (blurModeMenu)
            {
                const UINT fullModeFlags = MF_STRING |
                    (m_blurMode == BlurMode::FullDesktop ? MF_CHECKED : 0);
                const UINT overlapModeFlags = MF_STRING |
                    (m_blurMode == BlurMode::OverlapOnly ? MF_CHECKED : 0);
                AppendMenuW(blurModeMenu, fullModeFlags, kMenuModeFullDesktop, L"Full desktop blur");
                AppendMenuW(blurModeMenu, overlapModeFlags, kMenuModeOverlapOnly, L"Overlap-only app blur");
                AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(blurModeMenu), L"Blur mode (Ctrl+Alt+M)");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }

            HMENU performanceMenu = CreatePopupMenu();
            if (performanceMenu)
            {
                AppendMenuW(performanceMenu,
                    MF_STRING | (m_performanceProfile == PerformanceProfile::Responsive ? MF_CHECKED : 0),
                    kMenuProfileResponsive, L"Responsive (display refresh)");
                AppendMenuW(performanceMenu,
                    MF_STRING | (m_performanceProfile == PerformanceProfile::Balanced ? MF_CHECKED : 0),
                    kMenuProfileBalanced, L"Balanced (30 FPS max)");
                AppendMenuW(performanceMenu,
                    MF_STRING | (m_performanceProfile == PerformanceProfile::BatterySaver ? MF_CHECKED : 0),
                    kMenuProfileBatterySaver, L"Battery saver (20 FPS max)");
                AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(performanceMenu),
                    L"Performance profile");
                AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            }

            AppendMenuW(menu, MF_STRING, kMenuSettings, L"Settings...");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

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
            if (IsWinGetManagedInstall())
            {
                AppendMenuW(menu, MF_STRING | MF_GRAYED, kMenuCheckUpdates,
                    L"Updates managed by WinGet");
            }
            else
            {
                AppendMenuW(menu, MF_STRING, kMenuCheckUpdates, L"Check for updates");
                AppendMenuW(menu, m_updateAvailable ? MF_STRING : (MF_STRING | MF_GRAYED),
                    kMenuInstallUpdate, L"Install update and restart");
            }
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, kMenuExit, L"Exit FocusGlass");
            HideOverlay();
            SetForegroundWindow(m_host);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, point.x, point.y, 0, m_host, nullptr);
            DestroyMenu(menu);
            if (m_enabled && !m_exitRequested) ShowOverlay();
        }


        void StartUpdateCheck()
        {
            if (IsWinGetManagedInstall())
            {
                ShowBlurNotification(L"Updates are managed by WinGet. Run: winget upgrade --all");
                return;
            }

            if (m_updateAvailable)
            {
                ShowBlurNotification(L"A FocusGlass update is already downloaded. Install it from the menu.");
                return;
            }

            bool expected = false;
            if (!m_updateCheckRunning.compare_exchange_strong(expected, true))
            {
                ShowBlurNotification(L"FocusGlass is already checking for updates.");
                return;
            }

            if (m_updateThread.joinable())
                m_updateThread.join();

            const HWND host = m_host;
            m_updateThread = std::thread([this, host]()
            {
                try
                {
                    const auto result = CheckAndStageUpdate();
                    if (result.available)
                    {
                        {
                            std::lock_guard<std::mutex> lock(m_updateStateMutex);
                            m_pendingUpdateTag = result.tag;
                        }
                        if (!PostMessageW(host, kUpdateReadyMessage, 0, 0))
                            Log(L"An update was staged, but the application window could not be notified.");
                    }
                    else
                    {
                        Log(L"FocusGlass is up to date (build " + std::wstring(FOCUSGLASS_BUILD_TAG) + L").");
                    }
                }
                catch (const std::exception& error)
                {
                    Log(std::wstring(L"Update check failed: ") + winrt::to_hstring(error.what()).c_str());
                }
                catch (...)
                {
                    Log(L"Update check failed with an unknown error.");
                }
                m_updateCheckRunning.store(false);
            });
        }

        void InstallUpdateAndRestart()
        {
            if (IsWinGetManagedInstall() || !m_updateAvailable)
                return;

            try
            {
                const auto stagedPath = StagedUpdatePath();
                if (!std::filesystem::exists(stagedPath))
                    throw std::runtime_error("The staged update file is missing. Check for updates again.");

                const auto targetPath = GetCurrentExecutablePath();
                const auto scriptPath = UpdateDirectory() / L"apply-update.ps1";
                std::filesystem::create_directories(scriptPath.parent_path());

                static constexpr char script[] = R"POWERSHELL(
param(
    [Parameter(Mandatory=$true)][int]$ParentPid,
    [Parameter(Mandatory=$true)][string]$StagedPath,
    [Parameter(Mandatory=$true)][string]$TargetPath,
    [Parameter(Mandatory=$true)][string]$LogPath
)
$ErrorActionPreference = 'Stop'
try {
    $deadline = (Get-Date).AddSeconds(120)
    while (Get-Process -Id $ParentPid -ErrorAction SilentlyContinue) {
        if ((Get-Date) -gt $deadline) { throw 'Timed out waiting for FocusGlass to exit.' }
        Start-Sleep -Milliseconds 250
    }
    Start-Sleep -Milliseconds 500

    if (-not (Test-Path -LiteralPath $StagedPath -PathType Leaf)) { throw 'Staged update file was not found.' }
    if (-not (Test-Path -LiteralPath $TargetPath -PathType Leaf)) { throw 'Current FocusGlass executable was not found.' }

    $backupPath = "$TargetPath.previous"
    if (Test-Path -LiteralPath $backupPath) { Remove-Item -LiteralPath $backupPath -Force }
    Move-Item -LiteralPath $TargetPath -Destination $backupPath -Force
    try {
        Move-Item -LiteralPath $StagedPath -Destination $TargetPath -Force
        $newProcess = Start-Process -FilePath $TargetPath -PassThru
        Start-Sleep -Seconds 3
        $newProcess.Refresh()
        if ($newProcess.HasExited) { throw 'The updated FocusGlass process exited during startup.' }
        Remove-Item -LiteralPath $backupPath -Force
        Add-Content -LiteralPath $LogPath -Value "[$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')] Update installed and restarted successfully."
    }
    catch {
        if (Test-Path -LiteralPath $TargetPath) { Remove-Item -LiteralPath $TargetPath -Force }
        if (Test-Path -LiteralPath $backupPath) { Move-Item -LiteralPath $backupPath -Destination $TargetPath -Force }
        throw
    }
}
catch {
    try {
        Add-Content -LiteralPath $LogPath -Value "[$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')] Automatic update installation failed: $($_.Exception.Message)"
    } catch {}
}
)POWERSHELL";

                {
                    std::ofstream output(scriptPath, std::ios::binary | std::ios::trunc);
                    if (!output)
                        throw std::runtime_error("Could not create the update installer script.");
                    output.write(script, static_cast<std::streamsize>(sizeof(script) - 1));
                    if (!output)
                        throw std::runtime_error("Could not write the update installer script.");
                }

                wchar_t systemDirectory[MAX_PATH]{};
                const UINT systemLength = GetSystemDirectoryW(systemDirectory, ARRAYSIZE(systemDirectory));
                if (systemLength == 0 || systemLength >= ARRAYSIZE(systemDirectory))
                    throw std::runtime_error("Could not locate Windows PowerShell.");

                const auto powershellPath = std::filesystem::path(systemDirectory) /
                    L"WindowsPowerShell" / L"v1.0" / L"powershell.exe";
                if (!std::filesystem::exists(powershellPath))
                    throw std::runtime_error("Windows PowerShell 5.1 was not found.");

                const auto logPath = LogPath();
                std::wstring commandLine =
                    QuoteCommandLineArgument(powershellPath.wstring()) +
                    L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File " +
                    QuoteCommandLineArgument(scriptPath.wstring()) +
                    L" -ParentPid " + std::to_wstring(GetCurrentProcessId()) +
                    L" -StagedPath " + QuoteCommandLineArgument(stagedPath.wstring()) +
                    L" -TargetPath " + QuoteCommandLineArgument(targetPath.wstring()) +
                    L" -LogPath " + QuoteCommandLineArgument(logPath.wstring());

                std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
                mutableCommand.push_back(L'\0');

                STARTUPINFOW startup{};
                startup.cb = sizeof(startup);
                startup.dwFlags = STARTF_USESHOWWINDOW;
                startup.wShowWindow = SW_HIDE;
                PROCESS_INFORMATION process{};
                if (!CreateProcessW(powershellPath.c_str(), mutableCommand.data(),
                    nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                    nullptr, targetPath.parent_path().c_str(), &startup, &process))
                {
                    const DWORD error = GetLastError();
                    throw std::runtime_error("Could not launch the update installer (Windows error " +
                        std::to_string(error) + ").");
                }

                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                Log(L"Launching the update installer. FocusGlass will restart with the new build.");
                m_exitRequested = true;
                DestroyWindow(m_host);
            }
            catch (const std::exception& error)
            {
                const auto message = winrt::to_hstring(error.what());
                Log(std::wstring(L"Could not install update: ") + message.c_str());
                MessageBoxW(m_host, message.c_str(), L"FocusGlass update", MB_ICONERROR | MB_OK);
            }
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
                InvalidateSettingsWindow();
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

        void ToggleBlurMode()
        {
            const BlurMode nextMode = m_blurMode == BlurMode::OverlapOnly
                ? BlurMode::FullDesktop
                : BlurMode::OverlapOnly;
            SetBlurMode(nextMode);
        }

        void SetBlurMode(BlurMode mode)
        {
            if (m_blurMode == mode)
                return;

            m_blurMode = mode;
            m_layoutDirty = true;
            m_lastRenderTick = 0;
            if (!SaveBlurMode(mode))
                Log(L"Could not persist the selected blur mode.");

            const wchar_t* modeName = mode == BlurMode::OverlapOnly
                ? L"Overlap-only app blur"
                : L"Full desktop blur";
            UpdateTrayTip((std::wstring(L"FocusGlass - ") + modeName).c_str());
            ShowBlurNotification(modeName);
            InvalidateSettingsWindow();
            if (m_enabled)
                RenderLatest();
        }

        void SetAppearanceProfile(AppearanceProfile profile)
        {
            const WacOSThemeState wacos = ReadWacOSThemeState();
            m_wacosEnvironmentDetected = wacos.settingsFound;
            m_appearanceProfile = profile;
            m_resolvedAppearance = ResolveAppearance(profile, wacos);
            m_layoutDirty = true;
            m_cachedForegroundWindow = nullptr;
            m_lastRenderTick = 0;
            if (!SaveAppearanceProfile(profile))
                Log(L"Could not persist the selected appearance profile.");

            const std::wstring status = std::wstring(L"FocusGlass - ") +
                GetResolvedAppearanceName(m_resolvedAppearance) + L" appearance";
            UpdateTrayTip(status.c_str());

            const std::wstring notification = std::wstring(L"Appearance: ") +
                GetAppearanceProfileName(profile) + L" - " + GetResolvedAppearanceName(m_resolvedAppearance);
            ShowBlurNotification(notification.c_str());
            InvalidateSettingsWindow();
            if (m_enabled)
                RenderLatest();
        }

        void ToggleAppearanceProfile()
        {
            SetAppearanceProfile(m_appearanceProfile == AppearanceProfile::Windows11
                ? AppearanceProfile::Auto
                : AppearanceProfile::Windows11);
        }

        void RefreshAppearanceFromWacOS()
        {
            const WacOSThemeState wacos = ReadWacOSThemeState();
            const bool environmentChanged = m_wacosEnvironmentDetected != wacos.settingsFound;
            const ResolvedAppearance next = ResolveAppearance(m_appearanceProfile, wacos);
            m_wacosEnvironmentDetected = wacos.settingsFound;
            if (next == m_resolvedAppearance && !environmentChanged)
                return;

            m_resolvedAppearance = next;
            m_layoutDirty = true;
            m_cachedForegroundWindow = nullptr;
            m_lastRenderTick = 0;
            const std::wstring status = std::wstring(L"FocusGlass - ") +
                GetResolvedAppearanceName(m_resolvedAppearance) + L" appearance";
            UpdateTrayTip(status.c_str());
            InvalidateSettingsWindow();
            if (m_enabled)
                RenderLatest();
            Log(std::wstring(L"WacOS appearance changed: ") + GetResolvedAppearanceName(m_resolvedAppearance));
        }

        void SetPerformanceProfile(PerformanceProfile profile)
        {
            if (m_performanceProfile == profile)
                return;

            m_performanceProfile = profile;
            m_lastRenderTick = 0;
            if (!SavePerformanceProfile(profile))
                Log(L"Could not persist the selected performance profile.");

            const std::wstring status =
                std::wstring(L"FocusGlass - ") + GetPerformanceProfileName(profile) + L" profile";
            UpdateTrayTip(status.c_str());

            const std::wstring notification =
                std::wstring(GetPerformanceProfileName(profile)) + L": " +
                GetPerformanceProfileDescription(profile);
            ShowBlurNotification(notification.c_str());
            InvalidateSettingsWindow();
            if (m_enabled)
                RenderLatest();
        }

        void SetBlurLevel(int requestedLevel)
        {
            const int current = m_blurLevel->load(std::memory_order_relaxed);
            const int next = std::clamp(requestedLevel, kMinBlurLevel, kMaxBlurLevel);
            if (next == current)
                return;

            m_blurLevel->store(next, std::memory_order_relaxed);
            const std::wstring status = L"FocusGlass - " + std::to_wstring(next) +
                L"/5 blur (Ctrl+Alt+Up/Down)";
            UpdateTrayTip(status.c_str());

            const std::wstring message = L"Blur strength: " + std::to_wstring(next) + L"/5";
            ShowBlurNotification(message.c_str());
            Log(L"Blur strength changed to " + std::to_wstring(next) + L"/5.");
            InvalidateSettingsWindow();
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
            SetBlurLevel(next);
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

        void ReleaseGraphicsResources() noexcept
        {
            if (m_host)
                KillTimer(m_host, kIdleGraphicsReleaseTimerId);
            m_idleReleasePending = false;
            HideOverlay();
            m_compositor.reset();
            if (m_capture) m_capture->Stop();
            m_capture.reset();
            m_lastRenderTick = 0;
        }

        void StopGraphicsResources() noexcept
        {
            m_enabled = false;
            m_waitingForBlur = false;
            InvalidateSettingsWindow();
            if (m_host)
                KillTimer(m_host, kIdleLayoutPollTimerId);
            m_idlePollScheduled = false;
            ReleaseGraphicsResources();
        }

        bool EnsureGraphicsResources()
        {
            if (m_capture && m_compositor)
                return true;

            // Recover cleanly from a partially initialized capture/compositor pair.
            m_compositor.reset();
            if (m_capture)
            {
                m_capture->Stop();
                m_capture.reset();
            }

            try
            {
                m_capture = std::make_shared<CaptureEngine>(m_host);
                m_capture->Start(m_monitor);
                m_compositor = std::make_unique<focusglass::GpuCompositor>(
                    m_capture->Device(), m_capture->Context(), m_overlay,
                    m_monitor.width, m_monitor.height);
                Log(L"GPU capture and compositor started for an active blur target.");
                return true;
            }
            catch (const winrt::hresult_error& error)
            {
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                m_enabled = false;
                m_waitingForBlur = false;
                HideOverlay();
                Log(std::wstring(L"Could not initialize GPU capture: ") + error.message().c_str());
                UpdateTrayTip(L"FocusGlass - could not initialize GPU capture; see log");
            }
            catch (const std::exception& error)
            {
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                m_enabled = false;
                m_waitingForBlur = false;
                HideOverlay();
                Log(std::wstring(L"Could not initialize GPU capture: ") + winrt::to_hstring(error.what()).c_str());
                UpdateTrayTip(L"FocusGlass - could not initialize GPU capture; see log");
            }
            catch (...)
            {
                m_compositor.reset();
                if (m_capture) m_capture->Stop();
                m_capture.reset();
                m_enabled = false;
                m_waitingForBlur = false;
                HideOverlay();
                Log(L"Could not initialize GPU capture due to an unknown error.");
                UpdateTrayTip(L"FocusGlass - could not initialize GPU capture; see log");
            }
            return false;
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
                StopGraphicsResources();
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
                m_waitingForBlur = false;
                m_enabled = true;
                InvalidateSettingsWindow();
                ShowOverlay();

                if (m_enabled && !m_waitingForBlur && m_capture)
                    UpdateTrayTip(L"FocusGlass - GPU blur active (Ctrl+Alt+B to pause)");
            }
            catch (const std::exception& error)
            {
                StopGraphicsResources();
                Log(std::wstring(L"Could not resume FocusGlass: ") + winrt::to_hstring(error.what()).c_str());
                UpdateTrayTip(L"FocusGlass - could not resume; see log");
            }
            catch (...)
            {
                StopGraphicsResources();
                Log(L"Could not resume FocusGlass due to an unknown error.");
                UpdateTrayTip(L"FocusGlass - could not resume; see log");
            }
        }

        void ShowOverlay()
        {
            if (!m_overlay) return;
            // Keep the transparent host positioned/topmost, but do not show it
            // until a valid blur frame has actually been composited.
            SetWindowPos(m_overlay, HWND_TOPMOST, m_monitor.bounds.left, m_monitor.bounds.top,
                m_monitor.width, m_monitor.height, SWP_NOACTIVATE);
            RenderLatest();
        }

        void HideOverlay()
        {
            if (m_overlay) ShowWindow(m_overlay, SW_HIDE);
        }

        void RenderLatest()
        {
            if (!m_enabled || !m_overlay)
                return;
            if (m_settingsWindowOpen)
            {
                HideOverlay();
                return;
            }

            const bool overlapOnly
 = m_blurMode == BlurMode::OverlapOnly;
            HWND foreground = GetForegroundWindow();
            RECT foregroundRect{};

            if (!overlapOnly)
            {
                if (!foreground || foreground == m_host || foreground == m_overlay ||
                    foreground == GetShellWindow())
                {
                    m_layoutDirty = true;
                    m_cachedForegroundWindow = nullptr;
                    EnterNoBlurState();
                    return;
                }

                if (!GetVisibleFrameBounds(foreground, foregroundRect) ||
                    foregroundRect.right <= m_monitor.bounds.left || foregroundRect.left >= m_monitor.bounds.right ||
                    foregroundRect.bottom <= m_monitor.bounds.top || foregroundRect.top >= m_monitor.bounds.bottom)
                {
                    // Never apply full-desktop mode when focus is elsewhere.
                    m_layoutDirty = true;
                    m_cachedForegroundWindow = nullptr;
                    EnterNoBlurState();
                    return;
                }
            }

            // Window geometry and z-order change far less often than captured
            // frames. Calculate the mask even when capture is stopped so that
            // lightweight WinEvents can wake the renderer when a blur target appears.
            if (!m_layoutCacheEnabled || m_layoutDirty ||
                m_cachedBlurMode != m_blurMode ||
                (!overlapOnly && (m_cachedForegroundWindow != foreground ||
                    !RectanglesEqual(m_cachedForegroundRect, foregroundRect))))
            {
                if (overlapOnly)
                {
                    m_cachedLayout = BuildOverlapOnlyLayout(m_monitor, m_wacosEnvironmentDetected);
                    m_cachedForegroundWindow = nullptr;
                    m_cachedForegroundRect = RECT{};
                }
                else
                {
                    m_cachedLayout = BuildWindowLayout(
                        m_overlay, foreground, foregroundRect, m_monitor, m_wacosEnvironmentDetected);
                    m_cachedForegroundWindow = foreground;
                    m_cachedForegroundRect = foregroundRect;
                }
                m_cachedBlurMode = m_blurMode;
                m_layoutDirty = false;
            }

            const WindowLayout& layout = m_cachedLayout;
            if (!layout.shouldBlur)
            {
                EnterNoBlurState();
                return;
            }

            if (m_idlePollScheduled)
            {
                KillTimer(m_host, kIdleLayoutPollTimerId);
                m_idlePollScheduled = false;
            }
            if (m_idleReleasePending)
            {
                KillTimer(m_host, kIdleGraphicsReleaseTimerId);
                m_idleReleasePending = false;
            }

            if (m_waitingForBlur)
            {
                m_waitingForBlur = false;
                UpdateTrayTip(L"FocusGlass - blur target detected; starting GPU capture");
            }

            if (!EnsureGraphicsResources())
                return;

            std::shared_ptr<CaptureEngine::FrameSnapshot> frame;
            if (!m_capture->GetLatestFrame(frame) || !frame || frame->texture.get() == nullptr)
                return;

            const ULONGLONG now = GetTickCount64();
            const UINT frameInterval = GetFrameIntervalMs(m_performanceProfile);
            if (frameInterval != 0 && m_lastRenderTick != 0 &&
                now - m_lastRenderTick < frameInterval)
                return;

            try
            {
                // The retained WGC frame keeps the source texture valid until CopyResource completes.
                const focusglass::GlassTuning glassTuning = GetGlassTuning(m_resolvedAppearance);
                m_compositor->Render(frame->texture.get(), m_monitor.bounds, layout.clearRegions,
                    m_blurLevel->load(std::memory_order_relaxed), layout.blurRegions, glassTuning);
                m_lastRenderTick = GetTickCount64();
                ShowWindow(m_overlay, SW_SHOWNOACTIVATE);
            }
            catch (const winrt::hresult_error& error)
            {
                Log(std::wstring(L"GPU compositor failed: ") + error.message().c_str());
                StopGraphicsResources();
                UpdateTrayTip(L"FocusGlass - stopped after GPU error; see log");
            }
            catch (const std::exception& error)
            {
                Log(std::wstring(L"GPU compositor failed: ") + winrt::to_hstring(error.what()).c_str());
                StopGraphicsResources();
                UpdateTrayTip(L"FocusGlass - stopped after GPU error; see log");
            }
            catch (...)
            {
                Log(L"GPU compositor failed with an unknown error.");
                StopGraphicsResources();
                UpdateTrayTip(L"FocusGlass - stopped after GPU error; see log");
            }
        }

        void EnterNoBlurState() noexcept
        {
            HideOverlay();

            if (m_layoutCacheEnabled)
            {
                if (m_idlePollScheduled)
                {
                    KillTimer(m_host, kIdleLayoutPollTimerId);
                    m_idlePollScheduled = false;
                }
            }
            else if (!m_idlePollScheduled)
            {
                // If a WinEvent hook could not be installed, poll slowly only
                // while idle so an overlap can still wake capture automatically.
                m_idlePollScheduled = SetTimer(
                    m_host, kIdleLayoutPollTimerId, kIdleLayoutPollIntervalMs, nullptr) != 0;
                if (!m_idlePollScheduled)
                    Log(L"Could not schedule fallback idle window-layout polling.");
            }

            if ((m_capture || m_compositor) && !m_idleReleasePending)
            {
                // Keep the current GPU session briefly while windows are dragged
                // across one another. This avoids repeatedly destroying/recreating
                // D3D and WGC resources during rapid overlap changes.
                m_idleReleasePending = SetTimer(
                    m_host, kIdleGraphicsReleaseTimerId, kIdleGraphicsReleaseDelayMs, nullptr) != 0;
                if (!m_idleReleasePending)
                {
                    ReleaseGraphicsResources();
                    Log(L"Could not schedule idle GPU release; resources were released immediately.");
                }
            }

            if (!m_waitingForBlur)
            {
                m_waitingForBlur = true;
                UpdateTrayTip(L"FocusGlass - enabled; waiting for a blur target");
            }
        }

        static void DrawSettingsPanel(HDC dc, const RECT& rect,
            COLORREF fill, COLORREF border)
        {
            HBRUSH brush = CreateSolidBrush(fill);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HGDIOBJ oldBrush = SelectObject(dc, brush);
            HGDIOBJ oldPen = SelectObject(dc, pen);
            RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, 14, 14);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(brush);
            DeleteObject(pen);
        }

        static void DrawSettingsText(HDC dc, const wchar_t* text, RECT rect,
            COLORREF color, HFONT font, UINT format = DT_SINGLELINE | DT_VCENTER | DT_LEFT)
        {
            SetTextColor(dc, color);
            SetBkMode(dc, TRANSPARENT);
            HGDIOBJ oldFont = SelectObject(dc, font);
            DrawTextW(dc, text, -1, &rect, format);
            SelectObject(dc, oldFont);
        }

        void PaintSettingsWindow(HWND hwnd)
        {
            PAINTSTRUCT paint{};
            HDC target = BeginPaint(hwnd, &paint);
            if (!target)
                return;

            RECT client{};
            GetClientRect(hwnd, &client);
            const int width = client.right - client.left;
            const int height = client.bottom - client.top;
            HDC buffer = CreateCompatibleDC(target);
            HBITMAP bitmap = CreateCompatibleBitmap(target, std::max(1, width), std::max(1, height));
            if (!buffer || !bitmap)
            {
                if (bitmap) DeleteObject(bitmap);
                if (buffer) DeleteDC(buffer);
                EndPaint(hwnd, &paint);
                return;
            }

            HGDIOBJ oldBitmap = SelectObject(buffer, bitmap);
            const COLORREF background = RGB(12, 18, 27);
            const COLORREF surface = RGB(20, 29, 41);
            const COLORREF surfaceAlt = RGB(23, 35, 49);
            const COLORREF border = RGB(43, 59, 77);
            const COLORREF accent = RGB(86, 202, 236);
            const COLORREF accentFill = RGB(19, 53, 72);
            const COLORREF text = RGB(231, 239, 248);
            const COLORREF muted = RGB(143, 160, 179);
            const COLORREF green = RGB(89, 210, 174);

            HBRUSH backgroundBrush = CreateSolidBrush(background);
            FillRect(buffer, &client, backgroundBrush);
            DeleteObject(backgroundBrush);

            HFONT titleFont = CreateFontW(-25, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            HFONT sectionFont = CreateFontW(-11, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            HFONT bodyFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
            HFONT smallFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

            RECT iconCard{ 24, 22, 64, 62 };
            DrawSettingsPanel(buffer, iconCard, accentFill, accent);
            HPEN markPen = CreatePen(PS_SOLID, 2, RGB(193, 237, 249));
            HGDIOBJ oldPen = SelectObject(buffer, markPen);
            HGDIOBJ oldBrush = SelectObject(buffer, GetStockObject(HOLLOW_BRUSH));
            RoundRect(buffer, 33, 34, 48, 52, 5, 5);
            RoundRect(buffer, 41, 29, 56, 46, 5, 5);
            SelectObject(buffer, oldPen);
            SelectObject(buffer, oldBrush);
            DeleteObject(markPen);

            DrawSettingsText(buffer, L"FOCUSGLASS", RECT{ 80, 20, 360, 50 }, text, titleFont);
            DrawSettingsText(buffer, L"Desktop focus control center", RECT{ 82, 49, 360, 68 },
                muted, smallFont);

            const wchar_t* stateText = m_enabled ? L"ENABLED" : L"PAUSED";
            HBRUSH stateBrush = CreateSolidBrush(m_enabled ? green : muted);
            HPEN statePen = CreatePen(PS_SOLID, 1, m_enabled ? green : muted);
            HGDIOBJ oldStateBrush = SelectObject(buffer, stateBrush);
            HGDIOBJ oldStatePen = SelectObject(buffer, statePen);
            RECT dotRect{ width - 132, 34, width - 122, 44 };
            Ellipse(buffer, dotRect.left, dotRect.top, dotRect.right, dotRect.bottom);
            SelectObject(buffer, oldStateBrush);
            SelectObject(buffer, oldStatePen);
            DeleteObject(statePen);
            DeleteObject(stateBrush);
            DrawSettingsText(buffer, stateText, RECT{ width - 112, 27, width - 24, 52 },
                m_enabled ? green : muted, sectionFont, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

            DrawSettingsText(buffer, L"BLUR MODE", RECT{ 24, 82, 220, 101 }, muted, sectionFont);
            const int center = width / 2;
            const RECT fullCard{ 24, 108, center - 8, 198 };
            const RECT overlapCard{ center + 8, 108, width - 24, 198 };
            const bool fullSelected = m_blurMode == BlurMode::FullDesktop;
            DrawSettingsPanel(buffer, fullCard,
                fullSelected ? accentFill : surface,
                fullSelected ? accent : border);
            DrawSettingsPanel(buffer, overlapCard,
                fullSelected ? surface : accentFill,
                fullSelected ? border : accent);

            DrawSettingsText(buffer, L"FULL DESKTOP", RECT{ 42, 122, center - 24, 145 },
                fullSelected ? accent : text, sectionFont);
            DrawSettingsText(buffer, L"Blur the desktop behind the focused app.",
                RECT{ 42, 151, center - 24, 185 }, muted, smallFont, DT_WORDBREAK | DT_TOP);
            DrawSettingsText(buffer, L"OVERLAP-ONLY", RECT{ center + 26, 122, width - 42, 145 },
                fullSelected ? text : accent, sectionFont);
            DrawSettingsText(buffer, L"Blur only app windows covered by another app.",
                RECT{ center + 26, 151, width - 42, 185 }, muted, smallFont, DT_WORDBREAK | DT_TOP);

            DrawSettingsPanel(buffer, RECT{ 24, 216, width - 24, 311 }, surface, border);
            DrawSettingsText(buffer, L"BLUR STRENGTH", RECT{ 42, 228, 220, 249 }, muted, sectionFont);
            const int level = m_blurLevel->load(std::memory_order_relaxed);
            const std::wstring levelText = std::to_wstring(level) + L" / 5";
            DrawSettingsText(buffer, levelText.c_str(), RECT{ width - 104, 226, width - 42, 250 },
                accent, bodyFont, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

            const int sliderLeft = 64;
            const int sliderRight = width - 64;
            const int sliderY = 276;
            const int knobX = sliderLeft + (sliderRight - sliderLeft) * (level - 1) / 4;
            HBRUSH trackBrush = CreateSolidBrush(RGB(47, 62, 78));
            RECT trackRect{ sliderLeft, sliderY - 2, sliderRight, sliderY + 2 };
            FillRect(buffer, &trackRect, trackBrush);
            DeleteObject(trackBrush);
            HBRUSH activeTrackBrush = CreateSolidBrush(accent);
            RECT activeTrack{ sliderLeft, sliderY - 2, knobX, sliderY + 2 };
            FillRect(buffer, &activeTrack, activeTrackBrush);
            DeleteObject(activeTrackBrush);
            for (int tick = 0; tick < 5; ++tick)
            {
                const int x = sliderLeft + (sliderRight - sliderLeft) * tick / 4;
                HBRUSH tickBrush = CreateSolidBrush(tick + 1 <= level ? accent : muted);
                RECT tickRect{ x - 2, sliderY - 7, x + 2, sliderY + 7 };
                FillRect(buffer, &tickRect, tickBrush);
                DeleteObject(tickBrush);
            }
            HBRUSH knobBrush = CreateSolidBrush(text);
            HPEN knobPen = CreatePen(PS_SOLID, 2, accent);
            oldBrush = SelectObject(buffer, knobBrush);
            oldPen = SelectObject(buffer, knobPen);
            Ellipse(buffer, knobX - 9, sliderY - 9, knobX + 9, sliderY + 9);
            SelectObject(buffer, oldBrush);
            SelectObject(buffer, oldPen);
            DeleteObject(knobBrush);
            DeleteObject(knobPen);

            DrawSettingsPanel(buffer, RECT{ 24, 322, width - 24, 414 }, surface, border);
            DrawSettingsText(buffer, L"PERFORMANCE PROFILE",
                RECT{ 42, 329, 300, 350 }, muted, sectionFont);

            const int profileGap = 8;
            const int profileWidth = (width - 48 - profileGap * 2) / 3;
            const std::array<PerformanceProfile, 3> profiles{
                PerformanceProfile::Responsive,
                PerformanceProfile::Balanced,
                PerformanceProfile::BatterySaver
            };
            for (size_t index = 0; index < profiles.size(); ++index)
            {
                const int left = 24 + static_cast<int>(index) * (profileWidth + profileGap);
                const bool selected = m_performanceProfile == profiles[index];
                DrawSettingsPanel(buffer,
                    RECT{ left, 354, left + profileWidth, 403 },
                    selected ? accentFill : surfaceAlt,
                    selected ? accent : border);
                DrawSettingsText(buffer, GetPerformanceProfileName(profiles[index]),
                    RECT{ left + 10, 358, left + profileWidth - 8, 378 },
                    selected ? accent : text, sectionFont);
                DrawSettingsText(buffer, GetPerformanceProfileDescription(profiles[index]),
                    RECT{ left + 10, 380, left + profileWidth - 8, 397 },
                    muted, smallFont);
            }

            const int actionTop = 423;
            const int actionBottom = 504;
            const int gap = 10;
            const int actionWidth = (width - 48 - gap * 2) / 3;
            const int action1 = 24;
            const int action2 = action1 + actionWidth + gap;
            const int action3 = action2 + actionWidth + gap;
            DrawSettingsPanel(buffer, RECT{ action1, actionTop, action1 + actionWidth, actionBottom },
                surfaceAlt, border);
            DrawSettingsPanel(buffer, RECT{ action2, actionTop, action2 + actionWidth, actionBottom },
                surfaceAlt, border);
            DrawSettingsPanel(buffer, RECT{ action3, actionTop, width - 24, actionBottom },
                surfaceAlt, border);

            const bool startupEnabled = IsStartupShortcutEnabled();
            DrawSettingsText(buffer, L"START WITH WINDOWS",
                RECT{ action1 + 14, actionTop + 14, action1 + actionWidth - 10, actionTop + 34 },
                muted, sectionFont);
            DrawSettingsText(buffer, startupEnabled ? L"Enabled" : L"Disabled",
                RECT{ action1 + 14, actionTop + 42, action1 + actionWidth - 10, actionTop + 66 },
                startupEnabled ? green : text, bodyFont);

            DrawSettingsText(buffer, L"BLUR STATUS",
                RECT{ action2 + 14, actionTop + 14, action2 + actionWidth - 10, actionTop + 34 },
                muted, sectionFont);
            DrawSettingsText(buffer, m_enabled ? L"Pause blur" : L"Resume blur",
                RECT{ action2 + 14, actionTop + 42, action2 + actionWidth - 10, actionTop + 66 },
                text, bodyFont);

            DrawSettingsText(buffer, L"UPDATES",
                RECT{ action3 + 14, actionTop + 14, width - 38, actionTop + 34 },
                muted, sectionFont);
            DrawSettingsText(buffer, m_updateAvailable ? L"Ready to install" : L"Check for updates",
                RECT{ action3 + 14, actionTop + 42, width - 38, actionTop + 66 },
                m_updateAvailable ? green : text, bodyFont);

            DrawSettingsPanel(buffer, RECT{ 24, 520, width - 24, 625 }, surface, border);
            DrawSettingsText(buffer, L"KEYBOARD SHORTCUTS", RECT{ 42, 532, 260, 552 }, muted, sectionFont);
            DrawSettingsText(buffer, L"Ctrl + Alt + M   Switch blur mode",
                RECT{ 42, 558, center - 10, 580 }, text, smallFont);
            DrawSettingsText(buffer, L"Ctrl + Alt + B   Pause / resume",
                RECT{ center + 10, 558, width - 42, 580 }, text, smallFont);
            DrawSettingsText(buffer, L"Ctrl + Alt + Up / Down   Blur strength",
                RECT{ 42, 588, center - 10, 610 }, text, smallFont);
            DrawSettingsText(buffer, L"Ctrl + Alt + Q   Exit FocusGlass",
                RECT{ center + 10, 588, width - 42, 610 }, text, smallFont);

            if (titleFont) DeleteObject(titleFont);
            if (sectionFont) DeleteObject(sectionFont);
            if (bodyFont) DeleteObject(bodyFont);
            if (smallFont) DeleteObject(smallFont);

            BitBlt(target, 0, 0, width, height, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, oldBitmap);
            DeleteObject(bitmap);
            DeleteDC(buffer);
            EndPaint(hwnd, &paint);
        }

        void InvalidateSettingsWindow() noexcept
        {
            if (m_settingsWindow && IsWindowVisible(m_settingsWindow))
                InvalidateRect(m_settingsWindow, nullptr, TRUE);
        }

        void UpdateBlurLevelFromSlider(int x)
        {
            if (!m_settingsWindow)
                return;
            RECT client{};
            GetClientRect(m_settingsWindow, &client);
            const int sliderLeft = 64;
            const int sliderRight = client.right - 64;
            const int boundedX = std::clamp(x, sliderLeft, sliderRight);
            const float fraction = static_cast<float>(boundedX - sliderLeft) /
                static_cast<float>(std::max(1, sliderRight - sliderLeft));
            const int next = kMinBlurLevel + static_cast<int>(
                std::lround(fraction * static_cast<float>(kMaxBlurLevel - kMinBlurLevel)));
            SetBlurLevel(next);
        }

        void HandleSettingsClick(int x, int y)
        {
            RECT client{};
            GetClientRect(m_settingsWindow, &client);
            const int width = client.right;
            const int center = width / 2;

            if (y >= 108 && y <= 198)
            {
                SetBlurMode(x < center ? BlurMode::FullDesktop : BlurMode::OverlapOnly);
                return;
            }

            if (y >= 250 && y <= 300)
            {
                UpdateBlurLevelFromSlider(x);
                return;
            }

            if (y >= 354 && y <= 403 && x >= 24 && x < width - 24)
            {
                const int profileGap = 8;
                const int profileWidth = (width - 48 - profileGap * 2) / 3;
                const int profileIndex = std::clamp(
                    (x - 24) / (profileWidth + profileGap), 0, 2);
                SetPerformanceProfile(static_cast<PerformanceProfile>(profileIndex));
                return;
            }

            if (y < 423 || y > 504)
                return;

            const int gap = 10;
            const int actionWidth = (width - 48 - gap * 2) / 3;
            const int action1Right = 24 + actionWidth;
            const int action2Right = action1Right + gap + actionWidth;
            if (x < action1Right)
                ToggleStartupSetting();
            else if (x < action2Right)
                Toggle();
            else
                StartUpdateCheck();

            InvalidateSettingsWindow();
        }

        static LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT message,
            WPARAM wParam, LPARAM lParam)
        {
            App* self = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (message == WM_NCCREATE)
            {
                auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
                self = static_cast<App*>(create->lpCreateParams);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            }
            if (!self)
                return DefWindowProcW(hwnd, message, wParam, lParam);

            switch (message)
            {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT:
                self->PaintSettingsWindow(hwnd);
                return 0;
            case WM_LBUTTONDOWN:
            {
                const int x = GET_X_LPARAM(lParam);
                const int y = GET_Y_LPARAM(lParam);
                if (y >= 250 && y <= 300)
                {
                    self->m_sliderDragging = true;
                    SetCapture(hwnd);
                    self->UpdateBlurLevelFromSlider(x);
                }
                return 0;
            }
            case WM_MOUSEMOVE:
                if (self->m_sliderDragging && (wParam & MK_LBUTTON) != 0)
                    self->UpdateBlurLevelFromSlider(GET_X_LPARAM(lParam));
                return 0;
            case WM_LBUTTONUP:
                if (self->m_sliderDragging)
                {
                    self->m_sliderDragging = false;
                    if (GetCapture() == hwnd)
                        ReleaseCapture();
                    self->UpdateBlurLevelFromSlider(GET_X_LPARAM(lParam));
                }
                else
                {
                    self->HandleSettingsClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
                }
                return 0;
            case WM_CAPTURECHANGED:
                self->m_sliderDragging = false;
                return 0;
            case WM_KEYDOWN:
                if (wParam == VK_ESCAPE)
                {
                    ShowWindow(hwnd, SW_HIDE);
                    self->m_settingsWindowOpen = false;
                    self->m_layoutDirty = true;
                    self->m_cachedForegroundWindow = nullptr;
                    if (self->m_enabled)
                        self->ShowOverlay();
                    return 0;
                }
                if (wParam == VK_LEFT || wParam == VK_DOWN)
                {
                    self->SetBlurLevel(self->m_blurLevel->load(std::memory_order_relaxed) - 1);
                    return 0;
                }
                if (wParam == VK_RIGHT || wParam == VK_UP)
                {
                    self->SetBlurLevel(self->m_blurLevel->load(std::memory_order_relaxed) + 1);
                    return 0;
                }
                break;
            case WM_CLOSE:
                ShowWindow(hwnd, SW_HIDE);
                self->m_settingsWindowOpen = false;
                self->m_sliderDragging = false;
                self->m_layoutDirty = true;
                self->m_cachedForegroundWindow = nullptr;
                if (self->m_enabled)
                    self->ShowOverlay();
                return 0;
            case WM_DESTROY:
                self->m_settingsWindow = nullptr;
                self->m_settingsWindowOpen = false;
                return 0;
            }
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }

        void ShowSettingsWindow()
        {
            if (!m_settingsWindow)
            {
                const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
                const DWORD exStyle = WS_EX_TOOLWINDOW;
                RECT frame{ 0, 0, 640, 660 };
                AdjustWindowRectEx(&frame, style, FALSE, exStyle);
                m_settingsWindow = CreateWindowExW(exStyle, kSettingsClass, L"FocusGlass Settings",
                    style, CW_USEDEFAULT, CW_USEDEFAULT, frame.right - frame.left,
                    frame.bottom - frame.top, nullptr, nullptr, m_instance, this);
                if (!m_settingsWindow)
                {
                    Log(L"Could not create the FocusGlass settings window.");
                    return;
                }

                const BOOL darkMode = TRUE;
                const DWORD darkModeAttribute = 20; // DWMWA_USE_IMMERSIVE_DARK_MODE.
                DwmSetWindowAttribute(m_settingsWindow, darkModeAttribute,
                    &darkMode, sizeof(darkMode));
                const int roundedCorner = 2; // DWMWCP_ROUND.
                const DWORD cornerAttribute = 33; // DWMWA_WINDOW_CORNER_PREFERENCE.
                DwmSetWindowAttribute(m_settingsWindow, cornerAttribute,
                    &roundedCorner, sizeof(roundedCorner));
                if (m_ownedTrayIcon)
                {
                    SendMessageW(m_settingsWindow, WM_SETICON, ICON_SMALL,
                        reinterpret_cast<LPARAM>(m_ownedTrayIcon));
                    SendMessageW(m_settingsWindow, WM_SETICON, ICON_BIG,
                        reinterpret_cast<LPARAM>(m_ownedTrayIcon));
                }
            }

            // Keep the full-screen compositor off the settings window. It is a
            // configuration surface, not part of the desktop blur effect.
            m_settingsWindowOpen = true;
            ReleaseGraphicsResources();
            RECT workArea{};
            SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
            RECT windowRect{};
            GetWindowRect(m_settingsWindow, &windowRect);
            const int windowWidth = windowRect.right - windowRect.left;
            const int windowHeight = windowRect.bottom - windowRect.top;
            const int x = workArea.left + ((workArea.right - workArea.left) - windowWidth) / 2;
            const int y = workArea.top + ((workArea.bottom - workArea.top) - windowHeight) / 2;
            SetWindowPos(m_settingsWindow, HWND_TOP, x, y, 0, 0,
                SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            ShowWindow(m_settingsWindow, SW_SHOWNORMAL);
            SetForegroundWindow(m_settingsWindow);
            InvalidateRect(m_settingsWindow, nullptr, TRUE);
        }

        void Shutdown() noexcept
        {
            if (m_shutdown) return;
            m_shutdown = true;
            if (m_host)
            {
                KillTimer(m_host, kCaptureRestartTimerId);
                KillTimer(m_host, kUpdateCheckTimerId);
                KillTimer(m_host, kIdleGraphicsReleaseTimerId);
                KillTimer(m_host, kIdleLayoutPollTimerId);
            }
            if (m_updateThread.joinable())
                m_updateThread.join();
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
            UnregisterHotKey(m_host, kHotkeyToggleBlurMode);
            UnregisterHotKey(m_host, kHotkeyToggleAppearance);
            if (m_tray.hWnd) Shell_NotifyIconW(NIM_DELETE, &m_tray);
            if (m_settingsWindow) DestroyWindow(m_settingsWindow);
            if (m_ownedTrayIcon) DestroyIcon(m_ownedTrayIcon);
            m_ownedTrayIcon = nullptr;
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
        HICON m_ownedTrayIcon{};
        HWND m_settingsWindow{};
        bool m_settingsWindowOpen{ false };
        bool m_sliderDragging{ false };
        std::unique_ptr<focusglass::GpuCompositor> m_compositor;
        WindowLayout m_cachedLayout{};
        HWND m_cachedForegroundWindow{};
        RECT m_cachedForegroundRect{};
        BlurMode m_blurMode{ BlurMode::FullDesktop };
        BlurMode m_cachedBlurMode{ BlurMode::FullDesktop };
        PerformanceProfile m_performanceProfile{ PerformanceProfile::Balanced };
        AppearanceProfile m_appearanceProfile{ AppearanceProfile::Auto };
        ResolvedAppearance m_resolvedAppearance{ ResolvedAppearance::Windows11 };
        bool m_wacosEnvironmentDetected{ false };
        ULONGLONG m_lastRenderTick{};
        bool m_layoutCacheEnabled{ false };
        bool m_layoutDirty{ true };
        bool m_enabled{ false };
        bool m_shutdown{ false };
        bool m_exitRequested{ false };
        bool m_restoreAfterSystemChange{ false };
        bool m_waitingForBlur{ false };
        bool m_idleReleasePending{ false };
        bool m_idlePollScheduled{ false };
        bool m_updateAvailable{ false };
        std::atomic<bool> m_updateCheckRunning{ false };
        std::thread m_updateThread;
        std::mutex m_updateStateMutex;
        std::wstring m_pendingUpdateTag;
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
