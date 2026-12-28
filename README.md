# OSF Animation

OSF Animation is a native animation and scene-runtime framework for Starfield.


Key Features:
- Synced multi-actor AF/GLTF/GLB playback
- Engine-native Wwise loose-file audio playback
- [Standalone actor speech](docs/API.md#standalone-actor-speech) through Papyrus (`OSFVoice`) or C++ ([AISS example](docs/examples/aiss-voice/README.md))
- [Native player compose callbacks](docs/API.md#player-compose-callbacks) with shared hook ownership for OSF Locomotion
- Actor anchoring/pinning in the world
- Player-control and camera locks
- Optional full-screen fade effects
- Equipment hide/restore and scene-scoped equip
- Scene graphs with nodes, cues, actions, callbacks, and navigation
- Optional OSF Animation Browser addon with its own native DLL, the scene browser, animation library (4,600+ base-game clips incl. creatures), and emote wheel

## Documentation

- **Players:** [docs/SCENE_CAMERA.md](docs/SCENE_CAMERA.md) - scene orbit camera controls (mouse, keyboard, and controller), seamless free-fly handoff, and OSF Settings camera options.

- **Quest and mod authors** can start with the [Papyrus guide](docs/API.md) and see
  [OSF.psc](dist/Scripts/Source/OSF.psc) for scenes or [OSFVoice.psc](dist/Scripts/Source/OSFVoice.psc)
  for [actor speech](docs/API.md#standalone-actor-speech).

- **Pack authors:** [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md)
  ship animation scenes with JSON plus GLB/AF clips, no Papyrus or scripting required; full schema in [docs/SCENE_SCHEMA.md](docs/SCENE_SCHEMA.md).

## Requirements

- **SFSE**
- **Address Library for SFSE Plugins**
- **OSF Settings 1.3.1+** - owns engine settings, diagnostics, and hotkeys. Use [1.4.1 or newer](https://github.com/ozooma10/osf-settings/releases/tag/v1.4.1) to keep regular mod hotkeys working while a scene locks movement.

### Optional
- **OSF UI 2.1.1+** - required only if you select the optional **OSF Animation Browser** component during installation (provides the in-game browser and emote wheel). Open **OSF Animation Browser** in Settings' Launcher tab or bind an Animation hotkey.

## Installing or upgrading to 2.2.3

Install **OSF Animation v2.2.3.zip** with MO2 or Vortex. The FOMOD installer always installs the core engine and lets you choose between **Engine + Animation Browser** (requires OSF UI 2.1.1+, includes Starfield's Photo Mode poses, with the full vanilla/creature library and wheel emotes as optional Step 2 content) or **Engine Only** (no OSF UI required).
If you previously installed a separate `OSF Animation Browser` mod, remove it when upgrading to the unified archive.

To check playback with just the engine and its requirements, load a save and choose **OSF Settings → OSF Animation → Playback → Test Animation**. Return to gameplay to see your character cower for five seconds and receive a pass or fail notification. You can also run `cgf "OSF.Health"` from the console.

### Build (to compile from source)

- XMake 3.0.0+
- C++23 compiler, usually MSVC

## Build

```bat
xmake f -m releasedbg
xmake
```

`xmake` builds both native DLL targets. `xmake build "OSF Animation"` builds only the engine.
The engine source lives in `src/`; the browser extension owns `src/`, `ui/`,
and its native target under `extensions/browser/`.
The root build explicitly includes `extensions/browser/xmake.lua`.
When `XSE_SF_MODS_PATH` is set, xmake installs each plugin and its distribution files
under:

```text
%XSE_SF_MODS_PATH%\OSF Animation\
%XSE_SF_MODS_PATH%\OSF Animation Browser\
```

For local development, the browser builds and deploys to its own MO2 folder:

```powershell
pwsh -NoProfile -File tools/BuildBrowserAddon.ps1
```

That command builds the addon DLL, verifies the web view, and deploys both to `%XSE_SF_MODS_PATH%\OSF Animation Browser\` when the environment variable is set. The unified FOMOD release archive (including the optional Browser component) is built with `packaging/build-archive.ps1`.

The Papyrus API is exposed as `OSF.*`.

### Intellisense
```bat
xmake project -k compile_commands   
```

## License & Credits

OSF Animation is licensed under the **GNU General Public License v3.0** ([LICENSE](LICENSE)),
with an additional modding/linking exception - see [EXCEPTIONS](EXCEPTIONS).

It adapts and builds on several open-source projects; full attributions and licenses are in
[THIRD_PARTY.md](THIRD_PARTY.md). Most notably:

- **[NativeAnimationFrameworkSF](https://github.com/Deweh/NativeAnimationFrameworkSF)** (Deweh, GPL-3.0) - the ozz playback/graph plumbing OSF is adapted from.
- **[CALUMI.Animation](https://github.com/Calaverah/CALUMI.Animation)** (Calaverah, LGPL-3.0) - the engine-native `.af` / `skeleton.rig` decoder.
- **[CommonLibSF](https://github.com/libxse/commonlibsf)**, fastgltf, ozz-animation, zlib, nlohmann/json, and miniaudio.
