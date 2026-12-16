# FocusGlass

**Native Windows focus blur powered by Windows Graphics Capture, Direct3D 11, and DirectComposition.**

FocusGlass keeps the foreground application sharp while applying a GPU Gaussian blur to the desktop behind it. It is a lightweight, tray-based Windows utility—not a Windhawk mod.

The project currently targets the **primary display**. Normal application windows retain side-by-side workspace behavior: the blur is activated when an application window overlaps lower-z-order application windows. Small Windows shell flyouts, such as Quick Settings, are treated as transient surfaces so the desktop behind the flyout is blurred.

## Current build

- **Application line:** 1.0.0
- **Latest published CI package build:** 1.0.0.50
- **Architecture:** Windows x64
- **Latest release:** [Latest FocusGlass release](https://github.com/sayon-coder/macos-focus-blur/releases/latest)
- **Latest successful Windows build:** [Windows x64 build workflow](https://github.com/sayon-coder/macos-focus-blur/actions/workflows/windows-build.yml)

CI package versions use the format `1.0.0.<GitHub Actions run number>`. A successful build on `main` publishes a GitHub Release; pull-request builds are validation-only.

## Features

- **GPU blur pipeline:** Windows Graphics Capture keeps frames on the GPU. Direct3D 11 runs a downsample prefilter followed by separable horizontal and vertical Gaussian blur passes. The Gaussian kernel is calculated only when blur strength or output dimensions change; symmetric bilinear pairing reduces each blur pass from 25 texture samples to 13. Swap-chain render-target views are created lazily and reused instead of recreated every frame.
- **Precompiled shaders:** The build compiles the four HLSL entrypoints with the Windows SDK and embeds their bytecode in the executable. FocusGlass creates D3D11 shader objects directly from embedded bytecode; it does not compile HLSL at application startup.
- **DirectComposition overlay:** The full-screen composition overlay presents the blurred backdrop and foreground cutout without CPU pixel readback.
- **Foreground preservation:** The active application remains sharp with a rounded-corner cutout and a medium soft drop shadow.
- **Window-aware layout:** Overlapping background windows are blurred. Independent side-by-side windows remain sharp for normal application foregrounds.
- **Shell flyouts:** Quick Settings and other recognized transient shell surfaces trigger blur behind the flyout instead of leaving unrelated background windows sharp beside it. The code recognizes the legacy `ShellExperienceHost.exe` host and the Windows 11 `ShellHost.exe` / `ControlCenterWindow` host, as well as Start and Search shell hosts.
- **Protected UI regions:** Owned popups, Windows taskbars, and recognized WacOS shell surfaces (menu bar, Dock, Control Center, Spotlight, Notification Center, Dynamic Island and related backdrops) are kept sharp. When WacOS is not detected, the legacy 30-pixel top-bar safe area remains available; when WacOS is detected, FocusGlass protects the actual visible menu-bar window, whether it is positioned at the top or bottom.
- **Click-through overlay:** The overlay does not take focus or block interaction with the applications underneath it.
- **Adaptive capture lifecycle:** Window-event tracking remains active while idle, but Windows Graphics Capture and the GPU compositor are initialized only while an eligible blur target exists. When a blur target disappears, resources are released after a short grace period to avoid GPU recreation churn during window dragging. A low-frequency idle poll is used only if Windows event hooks cannot all be installed.
- **Render-efficiency profiles:** Responsive follows the display's normal presentation cadence; Balanced caps compositor presentation at 30 FPS; Battery saver caps it at 20 FPS. The selected profile is persisted. These profiles limit GPU rendering/presentation work, not the incoming Windows Graphics Capture callback rate.
- **Capture-loop protection:** The overlay is excluded from screen capture. FocusGlass refuses to start if Windows does not allow this protection.
- **Sleep/display recovery:** FocusGlass releases graphics resources before system suspend and attempts to recreate capture and compositor resources after resume or a display-configuration change.
- **Single-instance guard:** A named mutex prevents multiple FocusGlass overlays from running at once.
- **Appearance-adaptive compositor:** Windows 11 and WacOS/macOS-style appearances use the same native capture and blur pipeline with subtle profile-specific saturation, tint and corner treatment.
- **Live WacOS theme integration:** Auto appearance reads `%APPDATA%\\Shell\\ajustes.txt` and follows WacOS's Sequoia, Tahoe, Golden Gate or Leopard theme. FocusGlass listens for WacOS's registered `WacOSTemaMudou` broadcast, so theme changes apply without restarting FocusGlass.
- **Tray controls and global shortcuts:** Pause, resume, exit, change blur strength, choose the desktop appearance, configure sign-in startup, and check for updates without opening a settings window.

## Controls

| Action | Shortcut / location |
|---|---|
| Pause or resume blur | `Ctrl + Alt + B` |
| Exit FocusGlass | `Ctrl + Alt + Q` |
| Increase blur strength | `Ctrl + Alt + Up` |
| Decrease blur strength | `Ctrl + Alt + Down` |
| Toggle between Full desktop blur and Overlap-only app blur | `Ctrl + Alt + M` |
| Toggle Auto (WacOS) / Windows 11 appearance | `Ctrl + Alt + V` |
| Choose appearance profile | Tray menu → Appearance |
| Performance profile | Tray menu → Performance profile, or Settings |
| Pause or resume | Left-click the FocusGlass tray icon |
| Open the menu | Right-click the FocusGlass tray icon |

Blur strength has five levels. Level 1 is the default. The tray notification and menu show the current level. Blur strength currently resets to Level 1 when the application restarts.

## Desktop-shell appearance profiles

The **Appearance** tray submenu provides six choices:

- **Auto (follow WacOS):** the default. If `%APPDATA%\\Shell\\ajustes.txt` exists, FocusGlass reads the public WacOS theme flags and maps them to Sequoia, Tahoe, Golden Gate or Leopard. If the WacOS settings file is absent, Auto uses the Windows 11 appearance.
- **Windows 11:** neutral saturation and the existing Windows-style blur treatment.
- **macOS Sequoia, macOS Tahoe, macOS Golden Gate and Mac OS X Leopard:** manually select a visual material profile. Tahoe and Golden Gate use a restrained higher-saturation glass treatment; Sequoia and Leopard use their own subtler tuning.

WacOS stores its theme in `ajustes.txt` and broadcasts the registered Windows message `WacOSTemaMudou` after a theme change. FocusGlass listens for that message in Auto mode and refreshes the appearance without restarting. The current WacOS window-class names are also recognized so its Dock, menu bar, Control Center, Spotlight, notifications and Dynamic Island remain visible above the blur. The menu bar is protected using its live window rectangle, not a hard-coded top-edge strip; this also supports WacOS configurations that place the menu bar at the bottom.

Press `Ctrl + Alt + V` to switch between Auto (follow WacOS) and Windows 11. The tray submenu lets you choose any of the six profiles directly. The choice is saved in `HKCU\\Software\\FocusGlass`.

**Platform scope:** these appearance profiles let the Windows FocusGlass executable adapt to Windows 11 or a macOS-like WacOS desktop running on Windows. This does not make the current executable a native macOS application. A native macOS build would require a separate capture, window-tracking and GPU-rendering backend using macOS APIs such as ScreenCaptureKit and Metal.

The integration reads WacOS's settings file and identifies its documented Win32 window classes; it does not copy WacOS source code, fonts, icons or other bundled assets.

Performance profiles are persisted in HKCU\\Software\\FocusGlass:
- **Responsive:** no additional application-side frame-rate cap; presentation remains synchronized with the display.
- **Balanced:** at most 30 compositor presentations per second.
- **Battery saver:** at most 20 compositor presentations per second.

The profile limits expensive GPU blur/composite passes and presentation. Windows Graphics Capture itself may continue delivering frames at its normal rate.

The tray menu's **Blur mode** submenu offers two behaviours. Press **Ctrl + Alt + M** at any time to switch between them; the tray menu also shows the currently selected mode. **Overlap-only app blur is the default on first launch**; an explicitly selected mode is saved and restored on later launches:

- **Full desktop blur:** the existing behaviour, which blurs the desktop backdrop while preserving the foreground window and independent side-by-side windows.
- **Overlap-only app blur:** only the actually visible portions of application windows covered by another application window are blurred. The layout walks windows front-to-back and subtracts visible regions above each window, so an obscured middle window cannot incorrectly cover pixels visible from a lower window. Uncovered desktop, taskbars, owned popups, utility windows, recognized shell flyouts and the top menu-bar safe area remain sharp.

The selected blur mode is saved in the current user's HKCU\\Software\\FocusGlass registry settings and survives restarts. Window movement, visibility and z-order changes trigger a layout refresh. Overlap-only rendering uses a bounded region budget; if a mask exceeds that limit, FocusGlass skips the effect rather than silently blurring windows that should remain sharp.

The tray menu also includes **Start with Windows**. This creates or removes a shortcut in the current user's Startup folder; no administrator privileges are required. It takes effect at the next sign-in.

## Installation

### Standalone executable

1. Open the [latest GitHub Release](https://github.com/sayon-coder/macos-focus-blur/releases/latest).
2. Download `FocusGlass.exe`.
3. Put it in a stable, writable folder, for example `%LOCALAPPDATA%\Programs\FocusGlass`.
4. Run `FocusGlass.exe`.

The standalone Release executable does not require Visual Studio Build Tools, MSVC, the Windows SDK, .NET, or a separately installed Visual C++ Redistributable. Shader bytecode is embedded in the executable; the Windows SDK shader compiler is needed only to build FocusGlass, not to run it. It does require a supported Windows version and its built-in graphics components.

For standalone installations, FocusGlass checks for updates 20 seconds after launch and then every six hours. You can also choose **Check for updates** from the tray menu. When an update is available, FocusGlass downloads it in the background, verifies its SHA-256 digest, and asks whether to install and restart. The installer keeps a backup of the previous executable during the replacement.

**Important:** The release also contains `FocusGlass-Setup.exe`. That Inno Setup package is intended for the WinGet-managed installation path. Until the WinGet manifest is accepted into Microsoft's public catalog, use the standalone `FocusGlass.exe` for a self-updating installation. WinGet-managed installs disable the in-app updater to avoid two update systems competing.

### WinGet

The initial community manifest submission is in [microsoft/winget-pkgs PR #492960](https://github.com/microsoft/winget-pkgs/pull/492960). It is **not yet available in the default WinGet source**; Microsoft must complete validation and merge the submission first.

After the package is accepted, the intended installation and upgrade commands are:

```powershell
winget install --id SayonCoder.FocusGlass --exact
winget upgrade --all
```

WinGet-managed installations use WinGet for updates; the in-app updater is disabled for those installations. Future manifest update pull requests are configured in CI but remain disabled until the initial catalog submission is accepted and the repository's `WINGET_TOKEN` secret and `WINGET_PUBLISH_ENABLED=true` variable are configured. See [WinGet publishing notes](winget/README.md).

## Requirements

### To run a Release executable

- Windows 10 version 2004 (build 19041) or later, including Windows 11.
- x64 Windows and a graphics driver supporting Direct3D 11.
- No developer tools or separate runtime package are required for the statically linked Release executable.

### To build from source

- Visual Studio 2022 or Visual Studio 2022 Build Tools.
- **Desktop development with C++** workload and MSVC v143 x64 tools.
- Windows 10/11 SDK 10.0.20348.0 or newer, including C++/WinRT projection headers.
- PowerShell 5.1 or PowerShell 7.

No separate NuGet restore is required; the Windows SDK supplies the C++/WinRT headers used by the project.

## Build locally

1. Clone this repository.
2. Open PowerShell or Developer PowerShell for Visual Studio 2022.
3. Change to the repository directory.
4. Run:

   ```powershell
   Set-ExecutionPolicy -Scope Process Bypass -Force
   .\build.ps1
   ```

5. The Release executable is written to:

   ```text
   artifacts\x64\Release\FocusGlass.exe
   ```

The build script locates Visual Studio 2022/MSBuild and selects an installed Windows SDK version that contains the C++/WinRT headers. It runs the window-geometry regression executable, compiles all four embedded HLSL entrypoints with the Windows SDK `fxc.exe`, generates `src/GeneratedShaders.h` with the bytecode, then builds the application. The generated header is ignored by Git and recreated on each build.

Release builds use the statically linked MSVC runtime (`/MT`). Visual Studio Build Tools are needed to compile the application, not to run the resulting Release executable.

## GitHub Actions release pipeline

A push to `main` that changes application source, build files, installer files, or workflow files triggers the Windows x64 workflow. It:

1. Checks out the commit and stamps the executable with its commit identity.
2. Builds the Release x64 application on a hosted Windows runner.
3. Builds the per-user Inno Setup package.
4. Generates SHA-256 checksums for the executable and setup package.
5. Uploads the build artifacts.
6. Publishes a GitHub Release with the executable, installer, and checksums.
7. Optionally creates a WinGet manifest update pull request when WinGet publishing has been enabled.

A failed build does not publish a release. Pull-request builds do not publish releases.

## Known limitations and validation status

- **Primary display only.** Multi-monitor capture and per-monitor compositing are not implemented.
- **Quick Settings edge coverage remains hardware/build-specific.** The latest code recognizes both legacy and modern Windows shell hosts, but visual verification is still required on each supported Windows configuration.
- **Settings window:** Right-click the FocusGlass tray icon and select Settings to change blur mode, blur strength, startup behavior, pause/resume and update checks. The native settings window is created only when opened and is hidden on close; it uses Win32/GDI and adds no persistent UI framework process.
- **Blur strength is not persisted.** It returns to Level 1 on restart.
- **Adaptive capture fallback:** If one or more WinEvent hooks cannot be installed, FocusGlass uses a low-frequency idle layout poll. This fallback is less immediate than event-driven detection but avoids requiring a manual restart.
- **Some protected surfaces may not capture normally**, including secure desktop/UAC prompts, lock screen, protected video, and certain exclusive-fullscreen or elevated applications.
- **The overlay uses the primary monitor's dimensions.** Display changes trigger an automatic attempt to rebuild capture resources, but multi-monitor support remains out of scope.
- **Runtime behavior is hardware- and driver-dependent.** A successful CI build verifies compilation and packaging, not visual quality, frame pacing, GPU utilization, or recovery on every Windows configuration.

## Troubleshooting

- **Blur is not visible:** Confirm FocusGlass is running and not paused. Press `Ctrl + Alt + B` once to toggle it.
- **The app says it is already running:** Use the existing instance. If it is unresponsive, close all `FocusGlass.exe` processes in Task Manager and launch it again.
- **Blur disappears after sleep or a display change:** The application attempts automatic recovery. If recovery fails, check the log and toggle with `Ctrl + Alt + B`.
- **A shell flyout has sharp strips around its edges:** Capture a screenshot and inspect the diagnostic log before changing the mask logic again.

Logs are written to:

```text
%LOCALAPPDATA%\FocusGlass\FocusGlass.log
```

**Privacy note:** Normal builds do not log application window titles, process names, HWND values, or per-window screen rectangles. Review logs for local paths or other personal details before sharing them.

## License

FocusGlass is distributed under the [MIT License](LICENSE).
