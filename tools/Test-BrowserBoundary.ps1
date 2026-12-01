#requires -Version 7.2
[CmdletBinding()]
param([switch]$Force)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'WorkflowCache.ps1')
$null = Invoke-WorkflowCached -Stamp (Join-Path $repo 'build/workflow-cache/browser-boundary.json') -Force:$Force -Fingerprint {
    Get-WorkflowFingerprint -Paths @($PSCommandPath, "$PSScriptRoot/WorkflowCache.ps1", "$repo/src", "$repo/shared",
        "$repo/extensions/browser/src", "$repo/xmake.lua", "$repo/extensions/browser/xmake.lua",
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
    if ($coreSchema.dependencies.osfsettings -ne '1.2.0' -or $coreSchema.dependencies.PSObject.Properties['osfui'] -or
        $browserSchema.dependencies.osfui -ne '2.1.0' -or $browserSchema.dependencies.osfsettings -ne $coreSchema.dependencies.osfsettings) {
        throw 'Both components require Settings 1.2.0. Only Browser requires UI 2.1.0.'
    }
    $coreKeys = @(foreach ($group in $coreSchema.groups.PSObject.Properties) { foreach ($control in $group.Value) { $control.key } })
    $browserKeys = @(foreach ($group in $browserSchema.groups.PSObject.Properties) { foreach ($control in $group.Value) { $control.key } })
    $coreHotkeys = $coreSchema.PSObject.Properties['hotkeys']
    $browserHotkeys = $browserSchema.PSObject.Properties['hotkeys']
    if (($coreHotkeys -and $coreHotkeys.Value) -or @($coreKeys | Where-Object { $_ -like 'browser.*' -or $_ -like 'launch.*' }).Count -or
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
    $actions = @($coreSchema.contextualHotkeys.PSObject.Properties)
    $keymap = [IO.File]::ReadAllText((Join-Path $repo 'src/Input/SceneKeymap.h'))
    $entries = [regex]::Matches($keymap, '"(keys\.[A-Za-z]+)",\s*Verb::\w+,\s*0x([0-9A-Fa-f]+)')
    if ($entries.Count -ne $rows.Count -or $actions.Count -ne $rows.Count) { throw 'Scene binding counts differ.' }
    foreach ($entry in $entries) {
        $name = $entry.Groups[1].Value
        $row = @($rows | Where-Object key -ceq $name)
        $action = @($actions | Where-Object Name -ceq $name.Substring(5))
        if ($row.Count -ne 1 -or $action.Count -ne 1) { throw "Missing or duplicate scene binding: $name" }
        $binding = $action[0].Value
        $target = if ($binding -is [string]) { $binding } else { $binding.key }
        if ($target -cne $name -or $row[0].default -ne [Convert]::ToUInt32($entry.Groups[2].Value, 16)) {
            throw "Scene binding target or default differs: $name"
        }
    }
    foreach ($action in $actions) {
        if ($action.Name -in 'speedUpAlt', 'speedDownAlt') {
            if ($action.Value.alternateOf -cne ($action.Name -creplace 'Alt$', '')) {
                throw "Speed alternate must belong to its primary action: $($action.Name)"
            }
        } elseif ([string]::IsNullOrWhiteSpace($action.Value.context)) {
            throw "Missing player-facing scene context: $($action.Name)"
        }
    }
    if (!$coreSchema.contextualHotkeys.freecam -or $coreSchema.contextualHotkeys.freecam.gamepadDefault -ne 128) {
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
