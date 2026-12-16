# FocusGlass v0.1.1 patch notes

This source update addresses the compiler diagnostics reported from the first Windows build of v0.1-fixed.

- Removed duplicate WIN32_LEAN_AND_MEAN and NOMINMAX definitions; the project file already defines them.
- Replaced ambiguous using namespace winrt / using namespace Windows imports with explicit C++/WinRT namespace aliases.
- Qualified C++/WinRT helper APIs (com_ptr, check_hresult, put_abi, guid_of, get_activation_factory, etc.).
- Explicitly global-qualified CreateDirect3D11DeviceFromDXGIDevice.
- Renamed the blur buffer variable small to blurPixels to avoid collision with the legacy Windows RPC small typedef.
- Corrected SetWindowDisplayAffinity to receive the class member m_overlay rather than the undeclared g_overlay.
- Removed a constant-condition warning for the fixed top safe-area region.

The user's Windows build log confirms that this v0.1.1 source compiled successfully in Release x64 with MSBuild 17.14.60, MSVC v143 14.44.35207, and Windows SDK 10.0.26100.0. Runtime behavior has not yet been tested.


# FocusGlass v0.1.2 — Adjustable blur controls

- Added ten runtime blur-strength levels.
- Added **Ctrl + Alt + Up** to increase blur.
- Added **Ctrl + Alt + Down** to decrease blur.
- Added Increase blur / Decrease blur entries to the notification-area tray menu.
- Added a Windows notification showing the selected blur strength.
- Level 4 maps to the previous radius-7 default, so the default appearance should remain close to v0.1.1.
- Blur strength changes are read by the capture callback on the next processed frame.
- The selected level currently resets to 4 when the app restarts; persistent settings and a graphical settings window remain future work.

The v0.1.2 source changes have not yet been compiled on Windows. The user must rebuild and test before treating the shortcuts as verified.


# FocusGlass v0.1.3 — Runtime diagnostics and single-instance guard

- Added a named Windows mutex to prevent multiple FocusGlass instances from creating competing capture sessions and overlay windows.
- A second launch now displays an explicit “already running” message and exits without starting another capture session.
- Hotkey registration errors now log the Win32 error code to help distinguish conflicts from other registration failures.
- Preserved the v0.1.2 blur strength controls and defaults.

The v0.1.3 change has not yet been compiled on Windows or runtime-tested.


# FocusGlass v0.1.4 — Foreground mask, shadow, and portable Release runtime

- Fixed edge leakage: the previous mask cleared every window enumerated before the foreground window in z-order. v0.1.4 clears only the foreground window and its owned popups, leaving unrelated background/topmost windows covered by blur.
- Uses visible DWM frame bounds and a rounded-corner transparent foreground cutout.
- Added a medium soft drop shadow over the blurred backdrop, offset slightly downward.
- Release now links the MSVC runtime statically (/MT). This removes the separate VC++ Redistributable dependency from the Release executable; Windows OS APIs remain external system dependencies.
- Debug configuration retains its developer runtime.
- No startup registration or installer has been added.

The user must rebuild v0.1.4 on Windows and test the new mask and shadow. This version has not yet been compiled or runtime-tested.


# FocusGlass v0.1.5 — MSVC LONG/int shadow compile fix

- Explicitly typed the shadow edge-distance calculations as `std::max<int>`.
- Cast Win32 RECT LONG coordinates to int at the arithmetic boundary to avoid mixed-type initializer-list deduction errors C2672/C2737 in MSVC.
- No intended change to shadow shape, blur intensity, or foreground mask.

Not yet compiled on Windows. Rebuild and report any remaining compiler diagnostics.


# FocusGlass v0.2.0 — GPU rendering pipeline

- Replaced CPU staging readback, CPU box-blur passes, and UpdateLayeredWindow/GDI DIB composition.
- Capture callbacks retain the latest WGC frame and coalesce notifications. GPU context work remains on the UI/compositor thread.
- Added a GPU 3×3 prefilter/downsample and separable horizontal/vertical Gaussian pixel shaders.
- Added a final shader that composites blurred desktop pixels, rounded foreground cutout, preserved clear regions and medium shadow.
- Added a premultiplied-alpha DirectComposition swap chain.
- DirectComposition is hosted in a layered, click-through window; layered style and constant alpha are initialized for reliable pass-through.
- Added dcomp.lib and d3dcompiler.lib link dependencies. Release remains /MT.
- The build script now searches both Program Files and Program Files (x86) for VS 2022 installations, allowing it to work on more Windows CI images.

The v0.2.0 code is not yet compiled or runtime-tested on Windows. Validate shader compilation, DComp creation, click-through hit-testing, capture exclusion, alpha composition, edge mask, shadow, CPU/GPU use, frame pacing, and pause/exit controls.


## v0.2.0 flip-model back-buffer correction

- Queries `IDXGISwapChain3::GetCurrentBackBufferIndex()` before rendering each frame.
- Binds the RTV to the currently writable flip-model back buffer rather than assuming buffer index zero remains writable after Present.
- Requires the Windows 10+ IDXGISwapChain3 interface already available on the project's Windows 10 2004+ minimum target.


## v0.2.0 CI compile verification

- GitHub Actions Release x64 build succeeded on Windows Server 2022 (10.0.20348), Visual Studio 2022 Build Tools, MSVC v143, Windows SDK 10.0.26100.0.
- The follow-up build includes the IDXGISwapChain3 current-back-buffer-index fix.
- Actions artifact `FocusGlass-v0.2.0-windows-x64` was uploaded.
- This is a native C++ compile/link result only. Runtime HLSL compilation and live DirectComposition/GPU rendering have not been verified.

## Current v1.0.0 configuration
- Reduced blur strength choices from 10 to 5 levels (1–5).
- Set the default blur strength to level 1.
- Kept the existing blur radius curve for levels 1–5; levels 6–10 are no longer available.
- Product version remains v1.0.0.

 
## v1.0.0.40 — Geometry and release validation hardening

- Calculate overlap-only visibility front-to-back using visible-region subtraction rather than subtracting full rectangles of windows that may themselves be obscured.
- Add constexpr rectangle-subtraction regression checks for centered cutouts, full occlusion, edge-touching and half-window coverage.
- Fail closed when a window mask exceeds the compositor's bounded rectangle budget; do not silently truncate masks.
- Increase the full-desktop clear-mask budget to match the compositor's 128-rectangle constant-buffer capacity and reject oversized layouts safely.
- Remove verbose per-window diagnostics that recorded window titles, process names, handles and screen coordinates from normal logs.
- Validate all embedded HLSL shader entrypoints with the Windows SDK shader compiler before the native application build.

 
## v1.0.0.41 — Demand-driven capture and compositor lifecycle

- Keep lightweight WinEvent hooks active while the application is enabled.
- Initialize Windows Graphics Capture and the GPU compositor only when the current window layout contains a blur target.
- Release capture frames, capture session, compositor surfaces and overlay visibility when no blur target remains.
- Re-evaluate window geometry after foreground, move, create, hide, destroy and z-order events so overlap can wake capture automatically.
- Keep pause/resume and suspend/display-change recovery separate from the idle/no-blur state.
- Avoid showing an empty full-screen overlay before the first valid blurred frame is ready.

 
## v1.0.0.42 — Idle-transition debounce and hook fallback

- Add a short idle grace period before tearing down capture and GPU resources, avoiding repeated resource creation while windows are dragged through overlapping positions.
- Recheck current window geometry at grace-period expiry before releasing resources.
- Add a low-frequency idle layout poll only when one or more required WinEvent hooks cannot be installed.
- Stop idle timers while paused, on resume, and during shutdown.

 
## v1.0.0.43 — GPU blur kernel and swap-chain reuse

- Precompute Gaussian kernel weights on the CPU only when blur strength or blur texture dimensions change.
- Replace the 25 independent texture samples per blur pass with 13 bilinear-paired sample positions, preserving the symmetric 25-tap Gaussian kernel mathematically.
- Use separate cached horizontal and vertical blur constant buffers, eliminating per-frame blur-kernel updates.
- Lazily cache one render-target view per swap-chain back buffer rather than creating a COM render-target view on every frame.

 
## v1.0.0.46 — Native settings control center and tray identity

- Replace the generic Windows application tray glyph with a compact FocusGlass glass-mark icon drawn once at startup.
- Add an on-demand native dark settings window with blur-mode cards, a 1–5 blur-strength slider, startup toggle, pause/resume and update actions.
- Add an always-visible shortcut reference in the settings window.
- Keep the settings surface crisp by suspending the compositor while settings are open; re-evaluate the desktop layout when the window closes.
- Keep the application tray-based when settings are closed. No WebView, Electron or persistent animation loop is introduced.

 
## Build hardening — Embedded shaders and geometry regression executable

- Compile the four embedded HLSL entrypoints with the Windows SDK during the build and generate `src/GeneratedShaders.h` containing the compiled bytecode.
- Create D3D11 shader objects directly from the embedded bytecode at runtime; remove runtime HLSL compilation and the d3dcompiler link dependency.
- Add a Windows-native geometry test executable covering center subtraction, full occlusion, edge-touching, half coverage and multiple overlapping occluders.
- Run geometry tests and shader compilation before the application build in the local build script and GitHub Actions.

## v1.0.0.49 — Adaptive render profiles and protected overlap surfaces

- Add persistent **Responsive**, **Balanced (30 FPS)** and **Battery saver (20 FPS)** render profiles. Profiles cap compositor presentation work; they do not claim to change the Windows Graphics Capture callback rate.
- Expose the performance profile in the tray menu and native settings control center.
- Reset frame pacing when the profile changes or graphics resources are released so the next valid frame is not unnecessarily delayed.
- Explicitly clear utility windows and recognized Windows shell flyouts from overlap-only blur masks, preventing the topmost overlay from blurring Start/Search, Quick Settings, owned popups or the custom dock surface.
- Replace repeated per-app owned-popup enumerations with one protected-surface enumeration pass in overlap-only mode.
- Fix the native settings status indicator so its fill and outline reflect the active/paused state.

## v1.0.0.50 — Updater warning cleanup

- Replace implicit wide-character-to-narrow-string conversion for the release marker with explicit ASCII validation and conversion.
- Reject unexpected non-ASCII release tags rather than silently narrowing characters.
- Remove the MSVC C4244 conversion warning from the updater path.


# WacOS-aware appearance integration

- Added **Auto (follow WacOS)**, **Windows 11**, **macOS Sequoia**, **macOS Tahoe**, **macOS Golden Gate** and **Mac OS X Leopard** appearance profiles.
- Auto reads `%APPDATA%\\Shell\\ajustes.txt` using WacOS's documented theme flags and follows its registered `WacOSTemaMudou` theme-change broadcast.
- Added `Ctrl + Alt + V` to toggle between Auto (follow WacOS) and Windows 11. Manual appearance selection is available in the tray menu and persists under HKCU\\Software\\FocusGlass.
- Added subtle profile-specific compositor saturation, tint and rounded-cutout tuning without changing the existing Full desktop blur / Overlap-only blur modes.
- Explicitly recognizes WacOS Dock, menu bar, Control Center, Spotlight, Notification Center, Dynamic Island and related shell surfaces so the FocusGlass overlay cuts them out instead of blurring over them.
- Replaced the fixed top-only menu-bar assumption with live WacOS menu-bar window bounds. WacOS can place its menu bar at the bottom; the old 30-pixel top safe area remains the fallback when WacOS is not detected.
- Removed the obsolete Windhawk Dock class exception.
- Added unit tests for WacOS theme-flag parsing, including BOM, CRLF, whitespace and theme-precedence cases.
- This remains a Windows x64 application. The appearance profiles adapt its Windows UI behavior to WacOS; they do not constitute a native macOS port.
- No WacOS source code or bundled third-party assets are copied into FocusGlass.
