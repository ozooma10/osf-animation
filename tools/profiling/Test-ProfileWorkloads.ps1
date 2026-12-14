#requires -Version 7.2
<#
.SYNOPSIS
  Exercise and budget the profiling DLL in an isolated, disposable Starfield session.
.EXAMPLE
  .\tools\profiling\Test-ProfileWorkloads.ps1 -Interactive
.EXAMPLE
  .\tools\profiling\Test-ProfileWorkloads.ps1 -Workload idle,paired,eight-actors
#>
[CmdletBinding()]
param(
    [string]$HarnessRoot,
    [string]$ProfileDll,
    [string]$BrowserModRoot,
    [ValidatePattern('^[0-9A-Fa-f]{64}$')][string]$ExpectedHash,
    [string]$PapyrusImports,
    [string[]]$Workload,
    [ValidateSet('Readied','Sheathed')][string]$FirstPersonState = 'Readied',
    [ValidateRange(8,60)][int]$WindowSeconds = 14,
    [switch]$CatalogTrace,
    [switch]$FaceRefusal,
    [switch]$Interactive
)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
$toolsDir = $PSScriptRoot
$fixtureSource = Join-Path $repo 'test/profiling'
if (!$HarnessRoot) { $HarnessRoot = Join-Path (Split-Path $repo) 'OSF Test Harness' }
$harness = (Resolve-Path -LiteralPath $HarnessRoot).Path
if (!$ProfileDll) { $ProfileDll = Join-Path $repo 'build/profile/windows/x64/releasedbg/OSF Animation.dll' }
if (!$PapyrusImports) { $PapyrusImports = Join-Path (Split-Path $repo) 'PapyrusSource' }
$rules = (Get-Content -LiteralPath "$toolsDir/budgets.json" -Raw | ConvertFrom-Json -AsHashtable).scenarios
if ($CatalogTrace) {
    if ($FaceRefusal -or ($Workload -and ($Workload.Count -ne 1 -or $Workload[0] -ne 'catalog'))) {
        throw 'Use -CatalogTrace for a standalone catalog run.'
    }
    $Workload = @('catalog')
}
if (!$Workload) {
    if ($FaceRefusal) { $Workload = @() } else { $Workload = @($rules.Keys) }
}
foreach ($name in $Workload) { if (!$rules.Contains($name)) { throw "Unknown workload '$name'." } }
if ('camera' -in $Workload -and !$Interactive) { throw 'The camera workload sends mouse and keyboard input to the owned game. Pass -Interactive or select other workloads.' }

$Scenario = 'BackgroundSmoke'
. "$harness/scripts/Common.ps1"
. "$harness/scripts/Environment.ps1"
. "$harness/scripts/Reports.ps1"
$script:AllowInteractive = $false  # Keep background frame progression, opt in to input during camera only.
$source = Join-Path $script:Config.MO2 ('profiles/' + $script:Config.SourceProfile)
$compiler = Join-Path $script:Config.Game 'Tools/Papyrus Compiler/PapyrusCompiler.exe'
$browserRoot = if ($BrowserModRoot) { (Resolve-Path -LiteralPath $BrowserModRoot).Path } else { Join-Path $script:ModRoot 'OSF Animation Browser' }
$browserDll = Join-Path $browserRoot 'SFSE/Plugins/OSF Animation Browser.dll'
$viewRelative = 'SFSE/Plugins/OSF/UI/views/osf.animation/browser'
$browserView = Join-Path $browserRoot "$viewRelative/index.html"
$settingsDll = Join-Path $script:ModRoot 'OSF Testing - Settings/SFSE/Plugins/OSFSettings.dll'
$uiDll = Join-Path $script:ModRoot 'OSF UI/SFSE/Plugins/OSFUI.dll'
$enable = @('OSF UI','Address Library for SFSE Plugins')
if (!$BrowserModRoot) { $enable += 'OSF Animation Browser' }
foreach ($file in @($ProfileDll,$compiler,"$PapyrusImports/Starfield_Papyrus_Flags.flg",
    "$harness/build/bin/OSFTestHarness.dll","$harness/build/bin/OSFTestInput.exe",
    "$source/modlist.txt","$script:FixtureRoot/fixture.json",$browserDll,$browserView,$settingsDll,$uiDll,
    "$script:ModRoot/Auto Load/SFSE/Plugins/AutoStartSFSE.dll","$fixtureSource/workloads.osf.json",
    (Join-Path $script:Config.Game 'Data/Starfield.esm'))) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing live workload input: $file" }
}
$addressDir = Join-Path $script:ModRoot 'Address Library for SFSE Plugins/SFSE/Plugins'
if (!@(Get-ChildItem -LiteralPath $addressDir -Filter 'versionlib-*.bin' -File).Count) { throw "Missing Address Library data in $addressDir." }
$mods = @(Get-Content -LiteralPath "$source/modlist.txt")
foreach ($mod in $enable) {
    if (('-'+$mod) -notin $mods -and ('+'+$mod) -notin $mods) { throw "Missing required mod '$mod' in $source." }
}
$hash = (Get-FileHash -LiteralPath $ProfileDll).Hash
if ($ExpectedHash -and $hash -ine $ExpectedHash) { throw 'Profiling DLL SHA-256 does not match -ExpectedHash.' }
if (![Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($ProfileDll)).Contains('OSFAnimationProfilingBuild')) { throw 'Expected a development profiling DLL.' }

$script:ArtifactRoot = Join-Path $repo 'build/profiles'
$baseFixture = $script:FixtureRoot
$script:Config.TestProfile = 'OSF Animation Workload Profiling'
$script:ProfileRoot = Join-Path $script:Config.MO2 ('profiles/' + $script:Config.TestProfile)
$prefix = $script:Config.TestProfile
$script:HarnessModName = "$prefix - Harness"
$script:AutoLoadModName = "$prefix - Auto Load"
$payloadName = "$prefix - Payload"
$settingsName = "$prefix - Settings"
$outputName = "$prefix - Output"
$names = @($outputName,$payloadName,$settingsName,$script:HarnessModName,$script:AutoLoadModName)
if ($BrowserModRoot) { $candidateName = "$prefix - Browser"; $names += $candidateName }
$engineLog = Join-Path $script:GameDocuments 'SFSE/Logs/OSF Animation.log'
$paperLog = Join-Path $script:GameDocuments 'Logs/Script/User/OSFProfileSession.0.log'
$moPath = Join-Path $script:Config.MO2 'ModOrganizer.exe'
$script:RunManager = $null
$lock = $null
$outcome = 'failed'
$failure = 'Profiling did not complete.'
function Assert-ManagerClosed {
    if (@(Get-Process ModOrganizer -ErrorAction SilentlyContinue | Where-Object Path -EQ $moPath).Count) {
        throw "Close the existing Mod Organizer window for this installation before profiling."
    }
}
function Close-RunManager {
    if (@(Get-GameProcess).Count) { throw 'A game is still running.' }
    if ($script:RunManager -and !$script:RunManager.HasExited) {
        # The Process handle was obtained from this launch; never look up an arbitrary MO2 window.
        $null = $script:RunManager.CloseMainWindow()
        if (!$script:RunManager.WaitForExit(10000)) { throw 'The private MO2 window did not close normally.' }
    }
    Assert-ManagerClosed
}
try {
    $lock = [IO.File]::Open("$harness/state/runner.lock",'OpenOrCreate','ReadWrite','None')
    if (@(Get-GameProcess).Count) { throw 'An existing Starfield session is running.' }
    Assert-ManagerClosed
    $null = Start-RunArtifacts 'AnimationProfiling'
    $runPath = $script:Run.path
    Write-Host "Profiling artifacts: $runPath"
    $script:Run.interactive = [bool]$Interactive
    $runSources = @($PSCommandPath,"$fixtureSource/OSFProfileSession.psc","$fixtureSource/workloads.osf.json",
        "$fixtureSource/Run-ProfileCaptures.ps1","$toolsDir/budgets.json","$toolsDir/Measure-ReloadFrames.ps1","$toolsDir/Test-ProfileBudget.ps1")
    if ($FaceRefusal) { $runSources += "$fixtureSource/Invoke-FaceRefusal.ps1" }
    $sourceHashes = [ordered]@{}
    foreach ($file in $runSources) { $sourceHashes[[IO.Path]::GetFileName($file)] = (Get-FileHash -LiteralPath $file).Hash }
    $computer = Get-CimInstance Win32_ComputerSystem
    Write-JsonFile "$runPath/workload-identity.json" @{
        machine="$($computer.Manufacturer) $($computer.Model)";memoryBytes=$computer.TotalPhysicalMemory
        cpu=@(Get-CimInstance Win32_Processor | Select-Object -ExpandProperty Name)
        gpu=@(Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,CurrentHorizontalResolution,CurrentVerticalResolution)
        workloads=@($Workload);catalogTrace=[bool]$CatalogTrace;faceRefusal=[bool]$FaceRefusal;windowSeconds=$WindowSeconds;firstPersonState=$FirstPersonState;interactive=[bool]$Interactive;sources=$sourceHashes
    }
    $captures = Join-Path $runPath 'captures'
    $script:StateRoot = Join-Path $runPath 'state'
    $script:FixtureRoot = Join-Path $runPath 'fixture'
    [IO.Directory]::CreateDirectory($captures) | Out-Null
    [IO.Directory]::CreateDirectory($script:FixtureRoot) | Out-Null
    Copy-Item -LiteralPath "$baseFixture/fixture.json" -Destination $script:FixtureRoot
    foreach ($dir in 'saves','settings-values') { Copy-Tree "$baseFixture/$dir" "$script:FixtureRoot/$dir" }
    $script:SaveRoot = Join-Path $script:GameDocuments ("OSFTestingFixture/" + $script:Run.id)
    Write-JsonFile "$script:SaveRoot/.osf-test-harness.json" @{harnessRoot=$harness;runId=$script:Run.id}
    New-TemporaryMO2Directory profiles $script:ProfileRoot
    Get-ChildItem -LiteralPath $source -File | Copy-Item -Destination $script:ProfileRoot
    Write-JsonFile "$script:ProfileRoot/.osf-test-harness.json" @{harnessRoot=$harness;scenario='AnimationProfiling'}
    foreach ($name in $names) { New-TemporaryMO2Directory mods (Join-Path $script:ModRoot $name) }
    if ($BrowserModRoot) {
        $candidateRoot = Join-Path $script:ModRoot $candidateName
        Copy-Tree $browserRoot $candidateRoot
        $browserDll = Join-Path $candidateRoot 'SFSE/Plugins/OSF Animation Browser.dll'
        $browserView = Join-Path $candidateRoot "$viewRelative/index.html"
    }
    $payload = Join-Path $script:ModRoot $payloadName
    Copy-Tree "$repo/dist" $payload
    Copy-Item -LiteralPath $ProfileDll -Destination "$payload/SFSE/Plugins/OSF Animation.dll"
    if ((Get-FileHash -LiteralPath "$payload/SFSE/Plugins/OSF Animation.dll").Hash -cne $hash) { throw 'Staged profiling DLL changed.' }
    $viewDir = Split-Path $browserView
    $viewFiles = [ordered]@{}
    foreach ($file in (Get-ChildItem -LiteralPath $viewDir -Recurse -File | Sort-Object FullName)) {
        $viewFiles[[IO.Path]::GetRelativePath($viewDir, $file.FullName)] = (Get-FileHash -LiteralPath $file.FullName).Hash
    }
    $scripts = [ordered]@{}
    foreach ($name in 'OSF.pex','OSFAdvanced.pex','OSFVoice.pex') {
        $scripts[$name] = (Get-FileHash -LiteralPath "$payload/Scripts/$name").Hash
    }
    Write-JsonFile "$runPath/binary-identity.json" @{profileHash=$hash;papyrus=$scripts;browserHash=(Get-FileHash $browserDll).Hash;browserView=$viewFiles;uiHash=(Get-FileHash $uiDll).Hash;settingsHash=(Get-FileHash $settingsDll).Hash}
    $fixtureDir = Join-Path $payload 'OSF/ProfileSession'
    [IO.Directory]::CreateDirectory($fixtureDir) | Out-Null
    Copy-Item -LiteralPath "$fixtureSource/workloads.osf.json" -Destination $fixtureDir
    & "$repo/tools/BuildSmokeFixtures.ps1" -OutputRoot "$runPath/assets" -SkipPapyrus
    Copy-Item -LiteralPath "$runPath/assets/OSF/Smoke/head.glb","$runPath/assets/OSF/Smoke/tone.wav" -Destination $fixtureDir
    Push-Location $fixtureSource
    try {
        & $compiler "$fixtureSource/OSFProfileSession.psc" "-i=$fixtureSource;$repo/dist/Scripts/Source;$PapyrusImports" "-o=$payload/Scripts" "-f=$PapyrusImports/Starfield_Papyrus_Flags.flg"
        if ($LASTEXITCODE -or !(Test-Path -LiteralPath "$payload/Scripts/OSFProfileSession.pex")) { throw 'Profiling Papyrus fixture compilation failed.' }
    } finally { Pop-Location }
    Copy-Tree "$script:ModRoot/OSF Testing - Settings" "$script:ModRoot/$settingsName"
    Write-JsonFile "$script:ModRoot/$settingsName/SFSE/Plugins/OSFSettingsTestHarness.json" @{valuesDir="$script:StateRoot/settings-values";translationRegistration=$false}
    Copy-Tree "$script:ModRoot/Auto Load" "$script:ModRoot/$script:AutoLoadModName"
    $harnessPlugins = "$script:ModRoot/$script:HarnessModName/SFSE/Plugins"
    [IO.Directory]::CreateDirectory($harnessPlugins) | Out-Null
    Copy-Item -LiteralPath "$harness/build/bin/OSFTestHarness.dll" -Destination $harnessPlugins
    $lines = @($names | ForEach-Object { '+'+$_ }) + @($mods | ForEach-Object {
        if ($_ -match '^[+-](.*)$') {
            if ($Matches[1] -in $enable) { '+'+$Matches[1] } else { '-'+$Matches[1] }
        } else { $_ }
    })
    [IO.File]::WriteAllLines("$script:ProfileRoot/modlist.txt",$lines,[Text.UTF8Encoding]::new($false))
    foreach ($ini in 'Starfield.ini','StarfieldCustom.ini') { Set-IniValue "$script:ProfileRoot/$ini" 'General' 'sLocalSavePath' ([IO.Path]::GetRelativePath($script:GameDocuments,$script:SaveRoot)+'\') }
    Set-IniValue "$script:ProfileRoot/settings.ini" 'General' 'LocalSaves' 'false'
    Set-IniValue "$script:ProfileRoot/settings.ini" 'General' 'LocalSettings' 'true'
    Set-IniValue "$script:ProfileRoot/settings.ini" 'custom_overwrites' ($script:Config.Executable.Replace(' ','%20')) $outputName
    foreach ($key in 'bSaveOnPause','bSaveOnTravel','bSaveOnWait','bSaveOnRest') { Set-IniValue "$script:ProfileRoot/StarfieldPrefs.ini" 'GamePlay' $key '0' }
    . "$fixtureSource/Run-ProfileCaptures.ps1"
    $phaseFailures = [Collections.Generic.List[string]]::new()
    if ($CatalogTrace) {
        if ($caseErrors.Contains('catalog')) { throw $caseErrors['catalog'] }
        $stats = Read-JsonFile "$captures/catalog.stats.json"
        $archive = Get-Item -LiteralPath "$captures/catalog.trace.json.gz"
        if ($stats.mode -cne 'trace' -or $stats.label -cne 'catalog' -or !$archive.Length -or
            $stats.capture.ringWrapped -or $stats.capture.tornEvents -or $stats.capture.droppedDescs -or $stats.capture.droppedThreads) {
            throw 'Incomplete catalog trace. Inspect the retained stats and trace loss fields.'
        }
        $scopeNames = @($stats.scopes | Where-Object { $_.count -gt 0 } | ForEach-Object { $_.name })
        foreach ($scope in @('MainQueue.Task') + @($rules.catalog.scopes.Keys)) {
            if ($scope -cnotin $scopeNames) { throw "Catalog trace is missing $scope." }
        }
        $reload = & "$toolsDir/Measure-ReloadFrames.ps1" -TracePath $archive.FullName -LegacySynchronousScope
        Write-JsonFile "$runPath/reload-frames.json" $reload
        $reloadMaxMs = $rules.catalog.scopes['Registry.ReloadAll'].maxMs
        if ($reload.durationMs -gt $reloadMaxMs) {
            throw "Registry.ReloadAll duration measured $($reload.durationMs) ms, exceeds $reloadMaxMs ms."
        }
    } elseif ($Workload) {
        try {
            $reportPath = "$runPath/gates.json"
            try { & "$toolsDir/Test-ProfileBudget.ps1" -Directory $captures -Scenario $Workload -ReportPath $reportPath }
            catch { if (!(Test-Path -LiteralPath $reportPath)) { throw } }
            $report = Read-JsonFile $reportPath
            foreach ($row in $report.results) {
                if ($caseErrors.Contains($row.scenario)) {
                    $row.failures = @($row.failures) + "Workload failed: $($caseErrors[$row.scenario])"
                    $report.passed = $false
                }
            }
            Write-JsonFile $reportPath $report
            if (!$report.passed) {
                $failed = @($report.results | Where-Object { $_.failures.Count } | ForEach-Object { $_.scenario })
                throw "Workload or budget failed for: $($failed -join ', '). See $reportPath"
            }
        } catch { $phaseFailures.Add($_.Exception.Message) }
    }
    if ($FaceRefusal) {
        try {
            if ($script:Session) {
                Copy-Item -LiteralPath $engineLog -Destination "$runPath/budget-engine.log"
                Copy-Item -LiteralPath "$runPath/session.json" -Destination "$runPath/budget-session.json"
                Stop-TestGame
                Close-RunManager
            }
            $profileSettings = "$script:FixtureRoot/settings-values/osf.animation.engine.json"
            $engineSettings = Read-JsonFile $profileSettings
            if (!$engineSettings) { $engineSettings = @{formatVersion=1;values=@{}} }
            $engineSettings.values['logLevel'] = 'debug'
            Write-JsonFile $profileSettings $engineSettings
            Start-ProfileGameplay
            . "$fixtureSource/Invoke-FaceRefusal.ps1"
            Invoke-FaceRefusal
            Write-JsonFile "$runPath/diagnostic-result.json" @{name='face-refusal';passed=$true}
        } catch {
            Write-JsonFile "$runPath/diagnostic-result.json" @{name='face-refusal';passed=$false;error=$_.Exception.Message}
            $phaseFailures.Add("Face refusal diagnostic failed: $($_.Exception.Message)")
        }
    }
    if ($phaseFailures.Count) { throw ($phaseFailures -join ' ') }
    $outcome = 'passed'
    $failure = 'All selected workloads and diagnostics passed.'
} catch {
    $failure = $_.Exception.Message
    Write-Warning $failure
} finally {
    try {
        if ($script:Run) {
            try {
                if ($script:Session) { Stop-TestGame }
                if (Test-Path -LiteralPath $paperLog) { Copy-Item -LiteralPath $paperLog -Destination $script:Run.path }
                $marker = Read-JsonFile "$script:SaveRoot/.osf-test-harness.json"
                if ($marker -and $marker.ContainsKey('runId') -and $marker.runId -ceq $script:Run.id -and !@(Get-GameProcess).Count) {
                    $saveDir = Assert-ChildPath "$script:GameDocuments/OSFTestingFixture" $script:SaveRoot
                    foreach ($file in Get-ChildItem -LiteralPath $saveDir -File -Force) { Remove-Item -LiteralPath (Assert-ChildPath $saveDir $file.FullName) }
                    [IO.Directory]::Delete($saveDir)
                }
            } finally {
                try { Close-RunManager } catch {
                    # The harness retries its persistent directory journal on a future locked run.
                    # Suppress its immediate cleanup while another process owns the installation.
                    $script:Run.Remove('temporaryMO2Journal')
                    $script:Run.temporaryCleanup = @{status='deferred';reason=$_.Exception.Message}
                    $outcome = 'failed'
                    $failure += " Temporary MO2 cleanup deferred: $($_.Exception.Message)"
                }
                Finish-RunArtifacts $outcome $failure
            }
        }
    } finally { if ($lock) { $lock.Dispose() } }
}
if ($outcome -ne 'passed') { throw $failure }
