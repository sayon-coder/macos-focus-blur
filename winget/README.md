# WinGet publishing

Package identifier: `SayonCoder.FocusGlass`

The Windows build workflow now creates a per-user Inno Setup installer and publishes it as `FocusGlass-Setup.exe` alongside the standalone executable. The installer registers a stable Add/Remove Programs entry with the same package version as the WinGet manifest. It also marks the installation as WinGet-managed, which disables FocusGlass' separate in-app updater to prevent two update systems from racing.

## Initial community submission

The first version must be submitted to and accepted by the Microsoft community repository before the automated release action can update it.

1. Fork https://github.com/microsoft/winget-pkgs into the `sayon-coder` account.
2. Copy the version directory from `winget/manifests/s/SayonCoder/FocusGlass/<version>/` into the fork at `manifests/s/SayonCoder/FocusGlass/<version>/`.
3. Open a pull request from `sayon-coder/winget-pkgs` to `microsoft/winget-pkgs`.
4. Wait for Microsoft's manifest validation and review. The package is not discoverable by the public `winget` source until that PR is merged.

## Automatic version updates

After the initial package version is merged:

1. Create a **classic** GitHub Personal Access Token with the `public_repo` scope. The WinGet Releaser action currently requires a classic PAT with `public_repo` and `workflow` scopes; fine-grained tokens are not supported. The `workflow` scope lets it synchronize workflow files from the upstream catalog repository.
2. In this repository, open **Settings → Secrets and variables → Actions → Secrets** and add `WINGET_TOKEN` with that token.
3. Under **Variables**, add `WINGET_PUBLISH_ENABLED` with value `true`.

Each successful application build on `main` publishes a GitHub Release with a monotonically increasing package version (`1.0.0.<workflow-run-number>`). The Windows build workflow then uses WinGet Releaser to open an update PR against the fork. The update action is intentionally disabled until the initial community manifest is accepted.

Once Microsoft merges an update PR, `winget upgrade --all` will upgrade FocusGlass like any other catalog package.

## Installation migration

A raw `FocusGlass.exe` launched from an extracted ZIP is not a registered WinGet installation. After the package appears in the public catalog, exit that old copy and install the package once with:

```powershell
winget install --id SayonCoder.FocusGlass --exact
```

The installer uses the per-user location `%LOCALAPPDATA%\\Programs\\FocusGlass`, registers the package version for WinGet, and retargets an existing `FocusGlass.lnk` in the current user's Startup folder if one is present. After this one-time migration, use:

```powershell
winget upgrade --all
```

The GitHub in-app updater remains available for standalone ZIP installations; WinGet-managed installations use WinGet exclusively.
