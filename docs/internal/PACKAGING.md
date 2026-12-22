# Packaging OSF Animation

The engine and the optional browser/wheel ship in one unified FOMOD release archive (`OSF Animation v<version>.zip`), built from this repository under the version in `xmake.lua`. Browser sources live in `extensions/browser/`; the root `tools/` and `packaging/` scripts own the build, deployment, FOMOD installer, and release entry points.

The packager writes the build version into the staged FOMOD `info.xml`. When bumping `set_version` in `xmake.lua`, update both Settings schema versions and the Browser dependency on `osf.animation.engine`. `Test-BrowserBoundary.ps1` checks all three against the build version.

Player-facing install and upgrade notes are in the [README](../../README.md#installing-or-upgrading-to-220) and [migration guide](../V2_MIGRATION.md).
Release notes live in [CHANGELOG.md](../../CHANGELOG.md).

```powershell
packaging\build-archive.ps1
```

`build-archive.ps1` configures production `releasedbg` with `animation_smoke=n` and `profiling=n`, runs `tools/BuildProduction.ps1` (engine DLL) and `tools/BuildBrowserAddon.ps1 -NoDeploy` (separate production `OSF Animation Browser.dll`, npm dependency verification, browser tests/typecheck/build), stages all FOMOD folders, verifies the payload, and writes `packaging/out/OSF Animation v<version>.zip`. Build/install output stays in private staging under `build/packages`; packaging does not deploy to MO2. `-SkipBuild`, `-CompilePapyrus`, `-IncludePdb`, `-Jobs`, `-Version`, `-Tag`, and `-ResultPath` are available. The version must match `xmake.lua`. To deploy development builds, use ordinary `xmake` for the engine and `tools/BuildBrowserAddon.ps1` for the browser.

Packaging requires PowerShell 7.2+. Builds record source fingerprints (including dirty files and submodules), configuration, and output hashes in `build/engine-receipt.json` and `build/browser-receipt.json`. `-SkipBuild` requires both receipts and rejects missing receipts, changed source, changed artifacts, and instrumented DLLs. Ordinary `xmake` and `npm run build` do not issue release receipts; use `tools/BuildProduction.ps1`, `tools/BuildBrowserAddon.ps1 -NoDeploy`, or the smoke bench.

The packager rejects a PSC newer than its PEX and compares all compiled native signatures with the shipped PSC declarations and C++ registration names. Use `-CompilePapyrus` to refresh the scripts before building. These checks do not establish VM binding or `OSFTypes` struct layout in a running game.

The ZIP has a `.sha256` and `.manifest.json` companion. The manifest records the exact entry hashes and both engine and browser build receipts; the ZIP is reopened and every entry checked before publication to the final path. `-ResultPath <file>` writes the absolute manifest path for automation. Staging directories are retained for inspection. No archive is uploaded by this script.

The browser receipt binds the addon DLL, browser schema, and all generated view files together; neither can change after verification. `Test-BrowserBoundary.ps1` rejects private engine includes/linkage. Inside the unified archive, `Core/` and `Browser/` remain strictly separated with zero destination path collisions.

The FOMOD installer layout:
- **Core (required):** `OSF Animation.dll`, `OSF`/`OSFTypes`/`OSFAdvanced`/`OSFVoice` `.pex` and `.psc` files, `OSF/internal.osf.json`, the engine Settings schema (`osf.animation.engine.json`), and license documents. Contains no browser view, addon DLL, or vanilla/emote pack.
- **Step 1 — Components (`SelectExactlyOne`)** offers **Install OSF Animation Browser** by default. It requires OSF UI 2.1.1+ and installs `OSF Animation Browser.dll`, the web view, `osf.animation.browser.json`, Photo Mode poses, and license documents. **Engine Only (Skip Browser)** has no OSF UI requirement.
- **Step 2 — Browser Content (visible only when Browser is selected):** optional **Vanilla + Creature Animation Library** (`Library/`) and **Emote Wheel Content** (`Immersion/`).

The native bridge, world picking, browser sessions, wheel persistence, preferences, and hotkey registration live in `OSF Animation Browser.dll`. It consumes scene API 2.0 and engine services API 1.0, with no private engine sources or import library. `OSF.OpenBrowser()` is an optional forwarder. Core ships `osf.animation.engine.json` for playback, alignment, and diagnostics. Browser ships `osf.animation.browser.json`. OSF Settings loads and saves engine values with schema defaults when unsaved; Browser saves its preferences separately and its hotkeys need rebinding after the ID change. Replace any old engine or separate browser mods on upgrade so the obsolete `osf.animation.json` schema is removed. See [the engine services header](../../src/API/OSFEngineAPI.h) for callback and data lifetimes.

The archive excludes player settings, source maps, the developer-only `OSFTest` Papyrus script, and the browser's source and `node_modules`.
