# WinGet publishing

**Package identifier:** `SayonCoder.FocusGlass`  
**Manifest version submitted:** `1.0.0.34`  
**Microsoft catalog PR:** [microsoft/winget-pkgs #492960](https://github.com/microsoft/winget-pkgs/pull/492960)

The Windows build workflow creates a per-user Inno Setup package named `FocusGlass-Setup.exe` alongside the standalone `FocusGlass.exe`. The installer registers FocusGlass in Add/Remove Programs with the package version required by WinGet and marks the installation as WinGet-managed. FocusGlass detects that marker and disables its own in-app updater so two update mechanisms do not compete.

## Initial Microsoft submission status

As of November 30, 2026, the initial package submission is open in [PR #492960](https://github.com/microsoft/winget-pkgs/pull/492960).

- The PR's manifest files have been updated to version `1.0.0.34`.
- The installer URL and SHA-256 in the manifest match the published GitHub Release asset.
- Microsoft's CLA check has passed.
- Microsoft manifest validation and maintainer review are still required.
- The package is **not yet available** from the default public WinGet source. Do not expect `winget install` or `winget upgrade --all` to find it until the PR is merged and the catalog has synchronized.

The submitted manifest directory is:

`manifests/s/SayonCoder/FocusGlass/1.0.0.34/`

## Automatic version updates after the first merge

After the initial manifest is accepted and merged:

1. Create a **classic** GitHub Personal Access Token with the `public_repo` and `workflow` scopes. The configured WinGet Releaser action uses this token to update the fork and open manifest PRs; fine-grained tokens are not supported by the current action configuration.
2. In this repository, open **Settings → Secrets and variables → Actions → Secrets** and add `WINGET_TOKEN` with that token.
3. Under **Variables**, add `WINGET_PUBLISH_ENABLED` with value `true`.

Each successful application build on `main` publishes a GitHub Release with a monotonically increasing package version in the format `1.0.0.<workflow-run-number>`. When enabled, the Windows workflow uses WinGet Releaser to open an update PR against the `sayon-coder/winget-pkgs` fork. The publisher step is intentionally disabled until the initial public catalog entry has been merged and the token/variable have been configured.

Each subsequent package version must still pass Microsoft's manifest validation and be merged before it appears in the public WinGet catalog.

## Installation after catalog acceptance

A raw `FocusGlass.exe` launched from an extracted ZIP is not a registered WinGet installation. Once the initial package is accepted and visible in the default source, migrate to the managed installation:

```powershell
# Close the standalone FocusGlass instance first, then:
winget install --id SayonCoder.FocusGlass --exact
```

The per-user installer uses:

`%LOCALAPPDATA%\\Programs\\FocusGlass`

It registers the installed version for WinGet. If a `FocusGlass.lnk` shortcut already exists in the current user's Startup folder, the installer retargets it to the installed executable. After migration, use:

```powershell
winget upgrade --all
```

WinGet-managed installations use WinGet exclusively for updates. Standalone ZIP installations continue to use FocusGlass' in-app updater.
