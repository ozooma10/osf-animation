#requires -Version 7.2
# Build OSFComposeProbe first. Run one case per desktop watcher request.
[CmdletBinding()]
param([ValidateSet('Both','Animation','Locomotion')][string]$Case = 'Both')
$ErrorActionPreference = 'Stop'
$project = Split-Path $PSScriptRoot -Parent
$harness = [IO.Path]::GetFullPath((Join-Path $project '../OSF Test Harness'))
$Scenario = "Compose$Case"
foreach ($file in 'Common','Environment','Reports') { . (Join-Path $harness "scripts/$file.ps1") }

$script:Config.TestProfile = 'OSF Compose Testing'
$script:ProfileRoot = Join-Path $script:Config.MO2 "profiles/$($script:Config.TestProfile)"
$script:StateRoot = Join-Path $harness 'state/compose'
$script:ArtifactRoot = Join-Path $project 'build/compose-live'
$script:SavePrefix = 'OSFComposeTestingFixture'
$script:HarnessModName = 'OSF Compose Testing - Harness'
$script:AutoLoadModName = 'OSF Compose Testing - Auto Load'
$script:OutputModName = 'OSF Compose Testing Output'
$privateMods = @($script:OutputModName, $script:HarnessModName, $script:AutoLoadModName)
$products = @('OSF Animation','OSF Locomotion')
$enabled = @($products | Where-Object { $Case -eq 'Both' -or $_ -eq "OSF $Case" })
$probe = Join-Path $project 'build/compose-probe/OSFComposeProbe.dll'

function Prepare-ComposeProfile {
    $source = Join-Path $script:Config.MO2 "profiles/$($script:Config.SourceProfile)"
    New-TemporaryMO2Directory profiles $script:ProfileRoot
    Get-ChildItem -LiteralPath $source -File | Copy-Item -Destination $script:ProfileRoot
    Write-JsonFile (Join-Path $script:ProfileRoot '.osf-test-harness.json') @{harnessRoot=$script:HarnessRoot; scenario=$Scenario}
    foreach ($mod in $privateMods) {
        New-TemporaryMO2Directory mods (Join-Path $script:ModRoot $mod)
    }
    Copy-Tree (Join-Path $script:ModRoot 'OSF Testing - Auto Load') (Join-Path $script:ModRoot $script:AutoLoadModName)
    $plugins = Join-Path $script:ModRoot "$($script:HarnessModName)/SFSE/Plugins"
    [IO.Directory]::CreateDirectory($plugins) | Out-Null
    Copy-Item -LiteralPath (Join-Path $harness 'build/bin/OSFTestHarness.dll'),$probe,(Join-Path $script:ModRoot 'OSF Settings/SFSE/Plugins/OSFSettings.dll') -Destination $plugins
    Write-JsonFile (Join-Path $plugins 'OSFSettingsTestHarness.json') @{valuesDir=(Join-Path $script:Run.path 'settings-values'); translationRegistration=$false}

    $mods = $privateMods + $enabled
    $lines = foreach ($line in Get-Content -LiteralPath (Join-Path $source 'modlist.txt')) {
        $name = $line.TrimStart('+','-')
        if ($name -in $mods) { continue }
        if ($line.StartsWith('+') -and $name -notin @('Address Library for SFSE Plugins','Baka Achievement Enabler (SFSE)','Trainwreck - A Crash Logger')) {
            '-' + $name
        } else { $line }
    }
    Set-Content -LiteralPath (Join-Path $script:ProfileRoot 'modlist.txt') -Value (@($mods | ForEach-Object { '+' + $_ }) + $lines)
    foreach ($file in 'plugins.txt','loadorder.txt') {
        $path = Join-Path $script:ProfileRoot $file
        $keep = @(Get-Content -LiteralPath $path | Where-Object { $_.TrimStart('*') -notin @('OSFSettingsAcceptance.esm','OSFTest.esp','OSFUIBench.esm','idlequest.esp') })
        Set-Content -LiteralPath $path -Value $keep
    }
    $ini = Join-Path $script:ProfileRoot 'settings.ini'
    Set-IniValue $ini 'General' 'LocalSaves' 'false'
    Set-IniValue $ini 'General' 'LocalSettings' 'true'
    Set-IniValue $ini 'custom_overwrites' ($script:Config.Executable.Replace(' ','%20')) $script:OutputModName
    $custom = Join-Path $script:ProfileRoot 'StarfieldCustom.ini'
    Set-IniValue $custom 'Archive' 'bInvalidateOlderFiles' '1'
    Set-IniValue $custom 'Archive' 'sResourceDataDirsFinal' ''
    $relative = [IO.Path]::GetRelativePath($script:GameDocuments,$script:SaveRoot) + '\'
    foreach ($file in 'Starfield.ini','StarfieldCustom.ini') {
        Set-IniValue (Join-Path $script:ProfileRoot $file) 'General' 'sLocalSavePath' $relative
    }
    foreach ($key in 'bSaveOnPause','bSaveOnTravel','bSaveOnWait','bSaveOnRest') {
        Set-IniValue (Join-Path $script:ProfileRoot 'StarfieldPrefs.ini') 'GamePlay' $key '0'
    }
}

function Test-Modules($Game) {
    $modules = @($Game.Modules | Where-Object { $_.ModuleName -in @('OSF Animation.dll','OSF Locomotion.dll','OSFComposeProbe.dll') } | ForEach-Object {
        @{ name=$_.ModuleName; path=$_.FileName; sha256=(Get-FileHash -LiteralPath $_.FileName).Hash }
    })
    Write-JsonFile (Join-Path $script:Run.path 'loaded-modules.json') $modules
    foreach ($name in ($products + 'OSFComposeProbe')) {
        $loaded = @($modules | Where-Object { $_.name -eq "$name.dll" })
        if ($name -in $products -and $name -notin $enabled) {
            Assert-Test ($loaded.Count -eq 0) "$name is absent" $modules
            continue
        }
        $build = if ($name -eq 'OSFComposeProbe') { $probe } else { Join-Path $project "../$name/build/windows/x64/releasedbg/$name.dll" }
        Assert-Test ($loaded.Count -eq 1 -and $loaded[0].sha256 -eq (Get-FileHash -LiteralPath $build).Hash) "$name matches the build" $loaded
    }
}

$lock = $marker = $null
$token = [guid]::NewGuid().ToString('N')
$outcome = 'blocked'
$message = ''
try {
    $lock = [IO.File]::Open((Join-Path $harness 'state/runner.lock'),'OpenOrCreate','ReadWrite','None')
    if (@(Get-GameProcess).Count) { throw 'Starfield is already running.' }
    $moExe = Join-Path $script:Config.MO2 'ModOrganizer.exe'
    foreach ($mo in @(Get-Process -Name ModOrganizer -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $moExe })) {
        $null = $mo.CloseMainWindow()
        if (-not $mo.WaitForExit(10000)) { throw 'Idle MO2 did not close normally.' }
    }
    [IO.Directory]::CreateDirectory($script:StateRoot) | Out-Null
    $root = Start-RunArtifacts $Scenario
    Write-Host "Artifacts $root"
    Copy-Item -LiteralPath $PSCommandPath,(Join-Path $project 'test/ComposeProbe.cpp') -Destination (Join-Path $root 'scenario-source')
    $script:SaveRoot = Assert-ChildPath (Join-Path $script:GameDocuments $script:SavePrefix) (Join-Path $script:GameDocuments ($script:SavePrefix + '\' + $script:Run.id))
    $script:Run.saveDirectory = $script:SaveRoot
    Write-JsonFile (Join-Path $script:SaveRoot '.osf-test-harness.json') @{harnessRoot=$script:HarnessRoot}
    Prepare-ComposeProfile
    $state = Start-TestGame -RequiredTestMods ($privateMods + $enabled)
    Assert-Test ($state.loaded -and -not $state.snapshotStale) 'Loaded baseline gameplay' $state
    $game = Get-OwnedGame
    Test-Modules $game
    $marker = Join-Path ([IO.Path]::GetTempPath()) "OSFComposeProbe-$($game.Id).start"
    $log = Join-Path $script:Run.logs 'OSFComposeProbe.log'
    [IO.File]::WriteAllText($marker, $token)
    $line = Wait-Observed 'compose probe completion' {
        if (-not (Get-OwnedGame)) { throw '[failed] Game exited during probe.' }
        Get-Content -LiteralPath $log -Tail 15 -ErrorAction SilentlyContinue | Where-Object { $_ -like "*token=$token done=1*" } | Select-Object -Last 1
    } { param($value) $null -ne $value } 40
    Write-Host $line
    $stats = @{}
    foreach ($m in [regex]::Matches($line,'\b(\w+)=(\d+)\b')) { $stats[$m.Groups[1].Value] = [int]$m.Groups[2].Value }
    $script:Run.compose = $stats
    Assert-Test ($stats.failures -eq 0 -and $stats.pre -eq $stats.post -and $stats.writes -eq $stats.pre -and $stats.writes -ge 120 -and $stats.errorUm -le 100) 'One matching post and composed joint per pre' $stats
    $expectedStages = if ($Case -eq 'Animation') { 0 } else { $stats.pre }
    Assert-Test ($stats.stages -eq $expectedStages) 'Locomotion stage order matches installed modules' $stats
    if ($Case -eq 'Locomotion') {
        Assert-Test ($stats.idle -eq $stats.pre) 'Standalone updates without Animation' $stats
    } else {
        Assert-Test ($stats.idle -ge 40 -and $stats.clip -ge 40 -and $stats.released -ge 40 -and
            ($stats.idle + $stats.clip + $stats.fading + $stats.released) -eq $stats.pre) 'Callbacks before playback, during playback and after fade-out' $stats
    }
    $state = Get-GameState
    Assert-Test ($state.loaded -and -not $state.snapshotStale) 'Gameplay still responding' $state
    $message = "$Case passed with $($stats.pre) verified compose pairs."
    $outcome = 'passed'
} catch {
    $message = $_.Exception.Message
    if ($message.StartsWith('[failed]')) { $outcome = 'failed' }
    Write-Warning $_.ScriptStackTrace
    Write-Warning $message
} finally {
    try {
        if ($marker -and (Test-Path -LiteralPath $marker) -and [IO.File]::ReadAllText($marker) -eq $token) { Remove-Item -LiteralPath $marker }
        if ($script:Session) {
            try { Stop-TestGame } catch { $message += " Cleanup failed. $_"; $outcome = 'blocked' }
        }
        if ($script:Run) { Finish-RunArtifacts $outcome $message }
    } finally { if ($lock) { $lock.Dispose() } }
}
if ($outcome -eq 'blocked') { exit 2 }
if ($outcome -eq 'failed') { exit 1 }
exit 0
