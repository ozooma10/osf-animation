#requires -Version 7.2
[CmdletBinding()]
param([switch]$Force)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'WorkflowCache.ps1')
$null = Invoke-WorkflowCached -Stamp (Join-Path $repo 'build/workflow-cache/browser-boundary.json') -Force:$Force -Fingerprint {
    Get-WorkflowFingerprint -Paths @($PSCommandPath, "$PSScriptRoot/WorkflowCache.ps1", "$repo/src", "$repo/shared",
        "$repo/extensions/browser/src", "$repo/xmake.lua", "$repo/tools/xmake-development.lua", "$repo/extensions/browser/xmake.lua",
        "$repo/dist/SFSE/Plugins/OSF/Settings/schemas", "$repo/extensions/browser/dist/SFSE/Plugins/OSF/Settings/schemas")
} -Action {
    $public = @('OSFSceneAPI.h','OSFEngineAPI.h','OSFActorState.h','OSFPreparation.h','OSFCatalog.h','OSFClipScene.h','OSFUI.h','OSFSettings.h','OSFSettings_Diagnostics.h')
    $source = Join-Path $repo 'extensions/browser/src'
    foreach ($file in Get-ChildItem -LiteralPath $source -Recurse -File | Where-Object Extension -in '.cpp','.h') {
        foreach ($match in [regex]::Matches([IO.File]::ReadAllText($file.FullName), '(?m)^\s*#\s*include\s*"([^"]+)"')) {
            $include = $match.Groups[1].Value
            if ($include -match '(^|[\\/])\.\.([\\/]|$)') { throw "Private relative include: $include" }
            if (Test-Path -LiteralPath (Join-Path $source $include)) { continue }
            if (Test-Path -LiteralPath (Join-Path $repo "shared/$include")) { continue }
            if ($include -in $public -or $include -like 'RE/*' -or $include -like 'REX/*' -or $include -like 'SFSE/*' -or $include -like 'REL/*') { continue }
            throw "Browser includes a private engine file: $($file.Name): $include"
        }
    }
    $build = [IO.File]::ReadAllText((Join-Path $repo 'xmake.lua'))
    if ($build -notmatch 'includes\("extensions/browser"\)' -or $build -match 'target\("OSF Animation Browser"\)') {
        throw 'The root build must include the Browser extension target from its own directory.'
    }
    $extensionBuild = [IO.File]::ReadAllText((Join-Path $repo 'extensions/browser/xmake.lua'))
    $target = [regex]::Match($extensionBuild, '(?s)target\("OSF Animation Browser"\)(.*?)(?=\ntarget\(|\z)').Groups[1].Value
    if ($target -notmatch 'add_files\("src/\*\*\.cpp"\)' -or
        $target -match 'add_(files|deps|links)\([^\r\n]*("\.\./|"OSF Animation")' -or
        $target -match 'add_includedirs\([^\r\n]*"\.\./\.\./src"') { throw 'Browser target includes or links engine implementation.' }
    $core = [regex]::Match($build, '(?s)target\("OSF Animation"\)(.*?)(?=\ntarget\(|\z)').Groups[1].Value
    $core += [IO.File]::ReadAllText((Join-Path $repo 'tools/xmake-development.lua'))
    if ($core -match 'add_files\([^\r\n]*extensions/') { throw 'Browser implementation leaked into engine target.' }
    $private = @(Get-ChildItem -LiteralPath (Join-Path $repo 'src') -Recurse -File |
        Where-Object { $_.Extension -in '.cpp','.h' -and $_.FullName -notlike '*\Testing\*' -and $_.Name -notin @('OSFUI.h','BrowserForwarder.h') })
    foreach ($file in $private) {
        if ([IO.File]::ReadAllText($file.FullName) -match '#include "(API/(BrowserSession|UIBridge)|Serialization/WheelPins|(?:API/)?OSFUI|Util/KeywordLabel)') {
            throw "Engine depends on browser integration: $($file.FullName)"
        }
        if ([IO.File]::ReadAllText($file.FullName) -match 'clip-durations\.json|kUiDragScale|SetUiCursorVisible|ClipDurationCatalog|player\.emote\.|derivedDebugAnimation|MakeAnchorInFrontOfView') {
            throw "Browser cache/input policy leaked into engine: $($file.FullName)"
        }
    }
    $coreSchema = Get-Content (Join-Path $repo 'dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.engine.json') -Raw | ConvertFrom-Json
    $browserSchema = Get-Content (Join-Path $repo 'extensions/browser/dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.browser.json') -Raw | ConvertFrom-Json
    $version = [regex]::Match($build, '(?m)^[ \t]*set_version\("(\d+\.\d+\.\d+)"\)').Groups[1].Value
    if (-not $version) { throw 'Could not read the plugin version from xmake.lua.' }
    if ($coreSchema.version -cne $version -or $browserSchema.version -cne $version -or
        $browserSchema.dependencies.'osf.animation.engine' -cne $version) {
        throw "Both Settings schema versions and the Browser engine dependency must match xmake.lua ($version)."
    }
    if ($coreSchema.dependencies.osfsettings -ne '1.3.1' -or $coreSchema.dependencies.PSObject.Properties['osfui'] -or
        $browserSchema.dependencies.osfui -ne '2.1.1' -or $browserSchema.dependencies.osfsettings -ne $coreSchema.dependencies.osfsettings -or
        $coreSchema.expectedSettingsVersion -ne '1.3.1' -or $browserSchema.expectedSettingsVersion -ne '1.3.1') {
        throw 'Both components require Settings 1.3.1, also through expectedSettingsVersion for Settings 1.1 and older. Only Browser requires UI 2.1.1.'
    }
    $coreKeys = @(foreach ($group in $coreSchema.groups.PSObject.Properties) { foreach ($control in $group.Value) { if ($control.type -ne 'action') { $control.key } } })
    $browserKeys = @(foreach ($group in $browserSchema.groups.PSObject.Properties) { foreach ($control in $group.Value) { $control.key } })
    $coreHotkeys = $coreSchema.PSObject.Properties['hotkeys']
    $browserHotkeys = $browserSchema.PSObject.Properties['hotkeys']
    # The engine declares only contextual scene hotkeys; the browser keeps its own hotkeys.
    if (($coreHotkeys -and @($coreHotkeys.Value.PSObject.Properties | Where-Object { -not $_.Value.context }).Count) -or @($coreKeys | Where-Object { $_ -like 'browser.*' -or $_ -like 'launch.*' }).Count -or
        $browserKeys.Count -or 'debugNotifications' -in $coreKeys -or
        -not $browserHotkeys -or -not $browserHotkeys.Value.PSObject.Properties['openBrowser'] -or
        -not $browserHotkeys.Value.PSObject.Properties['openWheel']) {
        throw 'Browser schema must retain its hotkey IDs without duplicating preferences; engine must omit retired popup settings.'
    }
    $alignKeys = @(foreach ($group in $coreSchema.groups.PSObject.Properties) {
        if ($group.Name -clike 'Alignment - *') { $group.Value.key }
    })
    if ($alignKeys.Count -ne 12 -or @($alignKeys | Where-Object { $_ -cnotlike 'keys.align*' }).Count -or
        @($coreKeys | Where-Object { $_ -clike 'keys.align*' }).Count -ne 12) {
        throw 'The engine schema must declare all twelve alignment keys in its alignment groups.'
    }
    # Every legacy key retains its backing setting and default when Settings pairs the speed slots.
    $rows = @(foreach ($group in $coreSchema.groups.PSObject.Properties) { $group.Value | Where-Object type -eq 'key' })
    # Each contextual hotkey adopts its legacy setting with key; the speed actions also adopt their legacy alternates.
    $actions = @($coreSchema.hotkeys.PSObject.Properties)
    $alternateOf = { param($action) $field = $action.Value.PSObject.Properties['alternateKey']; if ($field) { $field.Value } }
    $slots = @(foreach ($action in $actions) { $action.Value.key; & $alternateOf $action })
    $keymap = [IO.File]::ReadAllText((Join-Path $repo 'src/Input/SceneKeymap.h'))
    $entries = [regex]::Matches($keymap, '"(keys\.[A-Za-z]+)",\s*Verb::\w+,\s*0x([0-9A-Fa-f]+)')
    if ($entries.Count -ne $rows.Count -or $slots.Count -ne $rows.Count) { throw 'Scene binding counts differ.' }
    foreach ($entry in $entries) {
        $name = $entry.Groups[1].Value
        $row = @($rows | Where-Object key -ceq $name)
        if ($row.Count -ne 1 -or @($slots | Where-Object { $_ -ceq $name }).Count -ne 1) { throw "Missing or duplicate scene binding: $name" }
        if ($row[0].default -ne [Convert]::ToUInt32($entry.Groups[2].Value, 16)) { throw "Scene binding default differs: $name" }
    }
    foreach ($action in $actions) {
        if ($action.Value.key -cne "keys.$($action.Name)") { throw "Scene action must keep its legacy setting: $($action.Name)" }
        $alternate = if ($action.Name -in 'speedUp', 'speedDown') { "keys.$($action.Name)Alt" } else { $null }
        if ((& $alternateOf $action) -cne $alternate) { throw "Only the speed actions keep a legacy alternate: $($action.Name)" }
        if ([string]::IsNullOrWhiteSpace($action.Value.label) -or [string]::IsNullOrWhiteSpace($action.Value.context)) {
            throw "Missing player-facing scene label or context: $($action.Name)"
        }
    }
    if (!$coreSchema.hotkeys.freecam -or $coreSchema.hotkeys.freecam.gamepadDefault -cne 'R3') {
        throw 'Free camera must default to right-stick click on a controller.'
    }
    # The view retains its picked cast/placement on hide. Keep the native invalidation
    # boundary at world replacement; UI tests exercise reopen, rescan and reset replay.
    $bridge = [IO.File]::ReadAllText((Join-Path $source 'API/UIBridge.cpp'))
    $hidden = [regex]::Match($bridge, '(?s)void OnHidden\(\)(.*?)(?=\n\t\tvoid OnRequestClose)').Value
    $reset = [regex]::Match($bridge, '(?s)if \(event == EngineEvent::WorldReset\)(.*?)(?=} else if)').Value
    if (-not $hidden -or -not $reset -or $hidden -match 'Clear\w*Tokens\(' -or $reset -notmatch 'UIBridgeWorld::ClearWorldTokens\(\)') {
        throw 'Picked browser references must survive hiding and be invalidated on world replacement.'
    }
    Write-Host 'Browser boundary: public headers only, independent target, no engine-to-browser implementation dependency; picks have world lifetime.'

}
