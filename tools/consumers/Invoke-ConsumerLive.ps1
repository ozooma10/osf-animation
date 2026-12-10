#requires -Version 7.2
<#
Runs one consumer-regression live scenario from manifest.json in a disposable
background Starfield session (private MO2 profile + pinned save fixture),
using the sibling OSF Test Harness primitives. Generalized from the December
2026 all-consumers audit runners (live.ps1 / packs.ps1 / wide.ps1 / hosts.ps1).

The runner always stages: the engine payload, OSF Settings (harness staging
copy), the OSF UI payload, the Auto Load mod, the harness plugin, and the
scenario probe (compiled here against compile-only stubs plus staged sources).
Scenario steps then layer consumer payloads on top. The probe runs via cgf and
every "CHECK <name> <bool>" line must be present and True.

Invoked by tools/test-consumers.ps1; can be run directly for one scenario.
#>
param(
    [Parameter(Mandatory)][string]$Scenario,
    [Parameter(Mandatory)][string]$EnginePath,
    [string]$UiPath,
    [string]$ArtifactRoot,
    [string]$SourceDescription
)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$repo = Split-Path (Split-Path $here -Parent) -Parent
$base = Split-Path $repo -Parent
# Common.ps1 assigns $script:ArtifactRoot, which is this same variable; keep the caller's value.
$requestedArtifactRoot = $ArtifactRoot
$h = Join-Path $base 'OSF Test Harness'
. "$h/scripts/Common.ps1"
. "$h/scripts/Environment.ps1"
. "$h/scripts/Reports.ps1"

$manifest = Get-Content -LiteralPath (Join-Path $here 'manifest.json') -Raw | ConvertFrom-Json
$spec = $manifest.liveScenarios.PSObject.Properties[$Scenario]?.Value
if (-not $spec) { throw "Unknown scenario '$Scenario'; manifest defines: $(@($manifest.liveScenarios.PSObject.Properties.Name | Where-Object { $_ -ne 'comment' }) -join ', ')" }
if (-not $UiPath) { $UiPath = Join-Path $base 'MO2/mods/OSF UI' }
foreach ($required in $EnginePath, $UiPath) {
    if (-not (Test-Path -LiteralPath $required)) { throw "Payload path missing: $required" }
}

function Resolve-WorkspacePath([string]$Relative) {
    if ([IO.Path]::IsPathRooted($Relative)) { return $Relative }
    return Join-Path $base $Relative
}

# The harness scripts run under strict mode, where reading an absent JSON
# property throws; optional manifest step fields go through this instead.
function Get-StepValue($Object, [string]$Name) {
    $property = $Object.PSObject.Properties[$Name]
    if ($property) { return $property.Value }
    return $null
}

$lock = [IO.File]::Open((Join-Path $script:StateRoot 'runner.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
$outcome = 'blocked'
$message = 'Incomplete'
try {
    if (@(Get-GameProcess).Count -or @(Get-Process ModOrganizer -ErrorAction SilentlyContinue).Count) { throw 'Desktop game or MO2 already in use' }
    $script:ArtifactRoot = if ($requestedArtifactRoot) { $requestedArtifactRoot } else { Join-Path $repo 'build/consumer-live' }
    $null = Start-RunArtifacts ('Consumer' + $Scenario)
    $script:Config.TestProfile = 'Consumer Regression ' + $script:Run.id
    $script:AutoLoadModName = $script:Config.TestProfile
    $script:HarnessModName = $script:Config.TestProfile
    $script:ProfileRoot = Join-Path $script:Config.MO2 ('profiles/' + $script:Config.TestProfile)
    $mod = Join-Path $script:ModRoot $script:Config.TestProfile
    New-TemporaryMO2Directory profiles $script:ProfileRoot
    New-TemporaryMO2Directory mods $mod
    $script:StateRoot = Join-Path $script:Run.path 'state'
    $script:SaveRoot = Join-Path $script:GameDocuments ('OSFTestingFixture/' + $script:Run.id)
    Write-JsonFile (Join-Path $script:SaveRoot '.osf-test-harness.json') @{ harnessRoot = $h.Replace('/', '\') }
    Write-JsonFile (Join-Path $script:ProfileRoot '.osf-test-harness.json') @{ harnessRoot = $script:HarnessRoot }
    $script:Run.saveDirectory = $script:SaveRoot
    $sourceProfile = Join-Path $script:Config.MO2 'profiles/Default'
    foreach ($f in Get-ChildItem $sourceProfile -File) { Copy-Item -LiteralPath $f.FullName -Destination $script:ProfileRoot }
    # Keep the private profile minimal; consumer helpers load without their external backends.
    $enabled = @($script:Config.TestProfile, 'Cassiopeia Papyrus Extender', 'All in one - v21 (1.16.242.0) SFSE Address Library', 'Undelayed Launching - Latest Version') + @(Get-StepValue $spec 'mo2Mods' | Where-Object { $_ })
    foreach ($name in @(Get-StepValue $spec 'mo2Mods' | Where-Object { $_ })) { if (-not (Test-Path -LiteralPath (Join-Path $script:ModRoot $name))) { throw "MO2 mod missing: $name" } }
    [IO.File]::WriteAllLines((Join-Path $script:ProfileRoot 'modlist.txt'), [string[]]@($enabled | ForEach-Object { '+' + $_ }))
    $plugins = @($spec.plugins)
    [IO.File]::WriteAllLines((Join-Path $script:ProfileRoot 'plugins.txt'), [string[]]@($plugins | ForEach-Object { '*' + $_ }))
    [IO.File]::WriteAllLines((Join-Path $script:ProfileRoot 'loadorder.txt'), [string[]]$plugins)
    $ini = Join-Path $script:ProfileRoot 'settings.ini'
    Set-IniValue $ini 'General' 'LocalSaves' 'false'
    Set-IniValue $ini 'General' 'LocalSettings' 'true'
    Set-IniValue $ini 'custom_overwrites' ($script:Config.Executable.Replace(' ', '%20')) $script:HarnessModName
    foreach ($n in 'Starfield.ini', 'StarfieldCustom.ini') {
        $p = Join-Path $script:ProfileRoot $n
        Set-IniValue $p 'General' 'sLocalSavePath' ('OSFTestingFixture\' + $script:Run.id + '\')
        Set-IniValue $p 'Archive' 'bInvalidateOlderFiles' '1'
        Set-IniValue $p 'Archive' 'sResourceDataDirsFinal' ''
        Set-IniValue $p 'Papyrus' 'bEnableLogging' '1'
        Set-IniValue $p 'Papyrus' 'bEnableTrace' '1'
    }
    $prefs = Join-Path $script:ProfileRoot 'StarfieldPrefs.ini'
    foreach ($key in 'bSaveOnPause', 'bSaveOnTravel', 'bSaveOnWait', 'bSaveOnRest') { Set-IniValue $prefs 'GamePlay' $key '0' }

    # Common payloads every scenario gets.
    Copy-Tree $EnginePath $mod
    Copy-Tree "$h/staging/OSF Settings" $mod
    Copy-Tree $UiPath $mod
    Copy-Tree (Join-Path $script:ModRoot 'Auto Load') $mod
    Copy-Item "$h/build/bin/OSFTestHarness.dll" (Join-Path $mod 'SFSE/Plugins')

    # Scenario staging steps.
    foreach ($step in $spec.steps) {
        switch ($step.kind) {
            'writeNeutralScene' {
                Write-JsonFile (Join-Path $mod 'OSF/test-neutral.osf.json') @{ schema = 2; nodes = @(@{ id = 'osf.fix.neutral'; roles = @(@{ name = 'player' }); stages = @(@{ loops = 0; clips = @('meshes/actors/human/animations/common/cower_idle.af') }) }) }
            }
            'copyTree' {
                $from = Resolve-WorkspacePath $step.from
                if (-not (Test-Path -LiteralPath $from)) { throw "copyTree source missing: $from" }
                $stepTo = Get-StepValue $step 'to'
                $to = if ($stepTo) { Join-Path $mod $stepTo } else { $mod }
                Copy-Tree $from $to
            }
            'copyFile' {
                $from = Resolve-WorkspacePath $step.from
                if (-not (Test-Path -LiteralPath $from)) { throw "copyFile source missing: $from" }
                $to = Join-Path $mod $step.to
                [IO.Directory]::CreateDirectory($to) | Out-Null
                Copy-Item -LiteralPath $from -Destination $to -Force
            }
            'expandCopy' {
                $archiveGlob = Get-StepValue $step 'archiveGlob'
                $archive = if ($archiveGlob) {
                    $candidates = @(Get-ChildItem (Resolve-WorkspacePath $archiveGlob))
                    if ($candidates.Count -ne 1) { throw "Expected exactly one archive for $archiveGlob, found $($candidates.Count)" }
                    $candidates[0].FullName
                } else { Resolve-WorkspacePath $step.archive }
                $expanded = Join-Path $script:Run.path ('expand-' + [IO.Path]::GetFileNameWithoutExtension($archive))
                Expand-Archive -LiteralPath $archive -DestinationPath $expanded
                $inner = Get-StepValue $step 'inner'
                $from = if ($inner) { Join-Path $expanded $inner } else { $expanded }
                $stepTo = Get-StepValue $step 'to'
                $to = if ($stepTo) { Join-Path $mod $stepTo } else { $mod }
                Copy-Tree $from $to
            }
            'enginePacks' {
                foreach ($name in $step.names) { Copy-Tree (Join-Path $repo ('dist/OSF/' + $name)) (Join-Path $mod ('OSF/' + $name)) }
            }
            default { throw "Unknown step kind '$($step.kind)'" }
        }
    }

    # Compile the probe against compile-only stubs plus whatever sources were staged.
    $probe = $spec.probe
    $probeFrom = Get-StepValue $spec 'probeFrom'  # workspace-relative, for probes owned by another test folder
    $probeSource = if ($probeFrom) { Resolve-WorkspacePath $probeFrom } else { Join-Path $here ('probes/' + $probe + '.psc') }
    if (-not (Test-Path -LiteralPath $probeSource)) { throw "Probe source missing: $probeSource" }
    $compiler = 'C:\Program Files (x86)\Steam\steamapps\common\Starfield\Tools\Papyrus Compiler\PapyrusCompiler.exe'
    # Stubs generated from the exact staged .pex come first, so the probe's
    # calls match the consumer version actually installed in this run.
    $generatedStubs = Join-Path $script:Run.path 'compile-stubs'
    $stubSources = @(Get-StepValue $spec 'compileStubs' | Where-Object { $_ } | ForEach-Object { Join-Path $mod $_ })
    if ($stubSources.Count) {
        foreach ($s in $stubSources) { if (-not (Test-Path -LiteralPath $s)) { throw "compileStubs source missing from staged mod: $s" } }
        $python = (Get-Command python -ErrorAction SilentlyContinue) ?? (Get-Command py -ErrorAction Stop)
        & $python.Source -I (Join-Path $here 'stubgen.py') $generatedStubs @stubSources *> (Join-Path $script:Run.path 'compile-stubs.log')
        if ($LASTEXITCODE) { throw "Stub generation failed; see compile-stubs.log" }
    }
    # This repo's API sources precede the staged ones so one probe also compiles for an
    # older engine; a call that engine lacks returns its empty value and fails its check.
    $imports = @($generatedStubs, (Join-Path $here 'probes'), (Join-Path $here 'probes/imports'), (Join-Path $repo 'dist/Scripts/Source'), (Join-Path $mod 'Scripts/Source'), (Join-Path $base 'PapyrusSource')) | Where-Object { Test-Path -LiteralPath $_ }
    $probeOut = Join-Path $script:Run.path 'probe'
    [IO.Directory]::CreateDirectory($probeOut) | Out-Null
    $compileLog = Join-Path $script:Run.path 'probe-compile.log'
    $compilerArgs = @(
        $probeSource
        ('-i=' + ($imports -join ';'))
        ('-o=' + $probeOut)
        ('-f=' + (Join-Path $base 'PapyrusSource/Starfield_Papyrus_Flags.flg'))
        '-ignorecwd'  # never treat the runner's working directory as an import root
    )
    & $compiler @compilerArgs *> $compileLog
    if ($LASTEXITCODE -or -not (Test-Path (Join-Path $probeOut ($probe + '.pex')))) { throw "Probe $probe failed to compile; see $compileLog" }
    Copy-Item (Join-Path $probeOut ($probe + '.pex')) (Join-Path $mod 'Scripts')

    $settingsValues = Join-Path $script:Run.path 'settings-values'
    [IO.Directory]::CreateDirectory($settingsValues) | Out-Null
    Write-JsonFile (Join-Path $mod 'SFSE/Plugins/OSFSettingsTestHarness.json') @{ valuesDir = $settingsValues; translationRegistration = $false }
    $script:Run.source = if ($SourceDescription) { $SourceDescription }
        else { "unrecorded: $EnginePath" }  # build/engine-receipt.json can describe an older build, so never guess from it
    $engineDll = Join-Path $EnginePath 'SFSE/Plugins/OSF Animation.dll'
    $engineHash = (Get-FileHash -LiteralPath $engineDll).Hash
    $script:Run.engineSha256 = $engineHash
    $script:Run.scenario = $Scenario

    $null = Start-TestGame -RequiredTestMods $enabled
    $engineModule = @((Get-OwnedGame).Modules | Where-Object ModuleName -eq 'OSF Animation.dll')
    Assert-Test ($engineModule.Count -eq 1 -and (Get-FileHash $engineModule[0].FileName).Hash -eq $engineHash) 'Loaded exact staged Animation DLL'
    $log = 'ConsumerCheck' + ([guid]::NewGuid().ToString('N').Substring(0, 12))
    $script:Run.probeLog = $log
    $null = Invoke-ConsoleCommand ('cgf "' + $probe + '.Run" "' + $log + '"')
    $observed = Wait-Observed 'consumer checks completed' {
        $f = Get-ChildItem -LiteralPath (Join-Path $script:GameDocuments 'Logs') -Filter ($log + '*.log') -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($f) { $lines = @(Get-Content -LiteralPath $f.FullName); if ($lines -match '\] DONE\s*$') { return $f.FullName } }
    } { param($v)[bool]$v } 100
    $lines = @(Get-Content -LiteralPath $observed)
    Copy-Item -LiteralPath $observed -Destination (Join-Path $script:Run.path 'consumer.log')
    $checks = @($lines | Where-Object { $_ -match '\] CHECK ' })
    foreach ($l in $checks) { Add-Evidence 'consumer' $l @{ passed = ($l -match ' True\s*$') } }
    # knownFailures: check name -> reason, for consumer-side breaks tracked
    # elsewhere. They are reported, not failed; one that passes is flagged so
    # its stale entry gets removed.
    $known = Get-StepValue $spec 'knownFailures'
    $knownNames = if ($known) { @($known.PSObject.Properties.Name) } else { @() }
    $nameOf = { param($line) ([regex]::Match($line, '\] CHECK (\S+) ')).Groups[1].Value }
    $failing = @($checks | Where-Object { $_ -notmatch ' True\s*$' })
    $bad = @($failing | Where-Object { (& $nameOf $_) -notin $knownNames })
    foreach ($l in $failing | Where-Object { (& $nameOf $_) -in $knownNames }) {
        $n = & $nameOf $l
        Write-Host "KNOWN-FAILURE: $Scenario/$n - $($known.$n)"
    }
    foreach ($l in $checks | Where-Object { $_ -match ' True\s*$' -and (& $nameOf $_) -in $knownNames }) {
        Write-Host "NOW-PASSING: $Scenario/$(& $nameOf $l) - remove it from knownFailures"
    }
    $expected = @(Select-String -Path $probeSource -Pattern 'Check\((?:logName|label),"([^"]+)"' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    $actual = @($checks | ForEach-Object { & $nameOf $_ })
    if (@(Compare-Object $expected $actual).Count -or $bad.Count) { throw ("[failed] " + $checks.Count + " checks recorded, failures: " + ($bad -join ' / ')) }
    $knownCount = $failing.Count
    $outcome = 'passed'; $message = "$($checks.Count - $knownCount) consumer checks passed$(if ($knownCount) { ", $knownCount known failures" })"
} catch {
    $message = $_.Exception.Message
    if ($message.StartsWith('[failed]')) { $outcome = 'failed' }
    Write-Warning ($message + ' ' + $_.ScriptStackTrace)
} finally {
    if ($script:Run) {
        Get-ChildItem -LiteralPath (Join-Path $script:GameDocuments 'Logs') -Recurse -File -ErrorAction SilentlyContinue | Where-Object { ($_.Name -like 'ConsumerCheck*' -or $_.Name -in @('Papyrus.0.log', 'osf_autonomous.0.log')) -and $_.LastWriteTimeUtc -ge ([DateTimeOffset]::Parse($script:Run.startedAt)).UtcDateTime } | Copy-Item -Destination $script:Run.path
        try { Stop-TestGame } catch { Write-Warning $_ }
        Finish-RunArtifacts $outcome $message
        Write-Host $script:Run.path
    }
    $lock.Dispose()
}
if ($outcome -ne 'passed') { exit 1 }
