#requires -Version 7.2
<#
Consumer regression suite: checks every known OSF Animation dependent
(tools/consumers/manifest.json) against the current engine.

  .\tools\test-consumers.ps1                 # offline audit only
  .\tools\test-consumers.ps1 -Live Consumers,Packs
  .\tools\test-consumers.ps1 -Live All       # offline audit + every live scenario
  .\tools\test-consumers.ps1 -Plan           # read-only: list what would run

Offline audit (no game): standalone registry inspection of every consumer's
scene/sound definitions, Papyrus bytecode contract validation against
dist/Scripts, and native decode of every referenced clip asset.

Live scenarios (background disposable game sessions through the sibling
OSF Test Harness): per-scenario consumer payload staging plus a compiled
Papyrus probe; see tools/consumers/Invoke-ConsumerLive.ps1.

Output: build/consumer-regression-<timestamp>/ with summary.json, per-group
registry reports, pex.json, assets.json, live run artifacts, and results.md.
#>
[CmdletBinding()]
param(
    [switch]$Plan,
    [switch]$SkipBuild,
    [string[]]$Live,
    [string]$EnginePath,
    [string]$UiPath
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$here = Join-Path $PSScriptRoot 'consumers'
$manifest = Get-Content -LiteralPath (Join-Path $here 'manifest.json') -Raw | ConvertFrom-Json
$allScenarios = @($manifest.liveScenarios.PSObject.Properties.Name | Where-Object { $_ -ne 'comment' })
# pwsh -File passes "A,B" as one string, so split it here as well.
$Live = @($Live | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if ($Live -contains 'All') { $Live = $allScenarios }
foreach ($s in $Live) { if ($s -notin $allScenarios) { throw "Unknown live scenario '$s'. Known: $($allScenarios -join ', ')" } }

if ($Plan) {
    Write-Host "Offline audit groups: $(@($manifest.offlineGroups.PSObject.Properties.Name | Where-Object { $_ -ne 'comment' }) -join ', ')"
    Write-Host "Pex contract consumers: $(@($manifest.pexConsumers.PSObject.Properties.Name | Where-Object { $_ -ne 'comment' }) -join ', ')"
    Write-Host "Live scenarios available: $($allScenarios -join ', ')"
    Write-Host "Requested live scenarios: $(if ($Live) { $Live -join ', ' } else { '(none)' })"
    $untested = @($manifest.consumers | Where-Object { -not $_.payload })
    foreach ($c in $untested) { Write-Host "No local payload (untestable): $($c.name) [nexus $($c.nexusId)]" }
    return
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$run = Join-Path $repo ("build/consumer-regression-" + $stamp)
[IO.Directory]::CreateDirectory($run) | Out-Null
Write-Host "Run directory: $run"

Push-Location $repo
try {
    if (-not $SkipBuild) {
        & xmake f -P $repo -y -p windows -a x64 -m releasedbg -o build --animation_smoke=n --profiling=n
        if ($LASTEXITCODE) { throw 'Configuration failed.' }
        foreach ($target in 'osf-scene-registry-test', 'osf-import-test', 'osf-af-import-test') {
            & xmake build -P $repo -y $target
            if ($LASTEXITCODE) { throw "Test binary build failed: $target" }
        }
    }

    # Offline audit.
    $python = (Get-Command python -ErrorAction SilentlyContinue) ?? (Get-Command py -ErrorAction SilentlyContinue)
    if (-not $python) { throw 'No python on PATH for the offline audit.' }
    & $python.Source (Join-Path $here 'audit.py') (Join-Path $run 'offline') 2>&1 | Tee-Object -FilePath (Join-Path $run 'offline.log')
    $offlineExit = $LASTEXITCODE
    $summary = Get-Content -LiteralPath (Join-Path $run 'offline/summary.json') -Raw -ErrorAction SilentlyContinue | ConvertFrom-Json

    # Live scenarios.
    $liveResults = @()
    if ($Live) {
        if (-not $EnginePath) {
            # Stage a receipt-style production engine payload into the run directory.
            $staging = Join-Path $run 'engine-staging'
            $savedMods = $env:XSE_SF_MODS_PATH
            $savedGame = $env:XSE_SF_GAME_PATH
            try {
                $env:XSE_SF_MODS_PATH = $staging
                $env:XSE_SF_GAME_PATH = $null
                & xmake f -P $repo -y -p windows -a x64 -m releasedbg -o build --animation_smoke=n --profiling=n
                if ($LASTEXITCODE) { throw 'Production configuration failed.' }
                & xmake build -P $repo -y -j4 'OSF Animation'
                if ($LASTEXITCODE) { throw 'Production engine build failed.' }
            } finally {
                $env:XSE_SF_MODS_PATH = $savedMods
                $env:XSE_SF_GAME_PATH = $savedGame
            }
            $EnginePath = Join-Path $staging 'OSF Animation'
            if (-not (Test-Path -LiteralPath (Join-Path $EnginePath 'SFSE/Plugins/OSF Animation.dll'))) { throw "Engine staging produced no payload at $EnginePath" }
        }
        foreach ($scenario in $Live) {
            Write-Host "=== Live scenario: $scenario ==="
            $scenarioArgs = @('-NoProfile', '-File', (Join-Path $here 'Invoke-ConsumerLive.ps1'), '-Scenario', $scenario, '-EnginePath', $EnginePath, '-ArtifactRoot', (Join-Path $run 'live'))
            if ($UiPath) { $scenarioArgs += @('-UiPath', $UiPath) }
            $scenarioOutput = @(& pwsh @scenarioArgs 2>&1 | ForEach-Object { Write-Host $_; "$_" })
            $liveResults += [pscustomobject]@{
                scenario = $scenario; passed = ($LASTEXITCODE -eq 0)
                notes = @($scenarioOutput | Where-Object { $_ -match '^(KNOWN-FAILURE|NOW-PASSING): ' })
            }
        }
    }

    # Report.
    $lines = @("# OSF Animation consumer regression", '', "Run $stamp. Engine repo at commit $(git -C $repo rev-parse --short HEAD 2>$null).", '')
    $lines += '## Offline audit'
    $lines += ''
    if ($summary) {
        if ($summary.problems.Count) { $lines += ($summary.problems | ForEach-Object { "- FINDING: $_" }) }
        else { $lines += '- Clean: no registry errors, contract mismatches, decode failures, or missing payloads.' }
    } else { $lines += "- BLOCKED: offline audit produced no summary (exit $offlineExit); see offline.log." }
    $lines += ''
    if ($summary -and $summary.assets) {
        $lines += '### Asset coverage (informational)'
        $lines += ''
        foreach ($p in $summary.assets.PSObject.Properties) {
            $a = $p.Value
            $lines += "- $($p.Name): $($a.decoded)/$($a.referenced) referenced clips decoded$(if ($a.missing.Count) { ", $($a.missing.Count) not installed locally" })$(if ($a.failed.Count) { ", $($a.failed.Count) FAILED decode" })"
        }
        $lines += ''
    }
    if ($Live) {
        $lines += '## Live scenarios'
        $lines += ''
        foreach ($r in $liveResults) {
            $lines += "- $($r.scenario): $(if ($r.passed) { 'passed' } else { 'FAILED (see live/ artifacts)' })"
            foreach ($n in $r.notes) { $lines += "  - $n" }
        }
        $lines += ''
    }
    $untested = @($manifest.consumers | Where-Object { -not $_.payload })
    if ($untested) {
        $lines += '## Not covered (no local payload)'
        $lines += ''
        foreach ($c in $untested) { $lines += "- $($c.name)$(if ($c.nexusId) { " (nexus $($c.nexusId))" }): $($c.notes)" }
    }
    Set-Content -LiteralPath (Join-Path $run 'results.md') -Value ($lines -join [Environment]::NewLine) -Encoding utf8NoBOM
    Write-Host "Results: $(Join-Path $run 'results.md')"
    $failed = ($offlineExit -ne 0) -or ($summary -and $summary.problems.Count) -or @($liveResults | Where-Object { -not $_.passed }).Count
    if ($failed) { exit 1 }
} finally {
    Pop-Location
}
