#requires -Version 7.2
<#
.SYNOPSIS
  Record and check one named OSF Animation workload in a running profiling override.
.DESCRIPTION
  Set up the gameplay described in budgets.json. -Workload runs after the window opens,
  allowing harness actions to drive the same workload on each revision. -Seconds is the
  minimum recording time including those actions. A completed dump is kept even on failure.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Scenario,
    [Parameter(Mandatory)][string]$Directory,
    [ValidateRange(1, 600)][int]$Seconds = 20,
    [scriptblock]$Workload,
    [switch]$Focus,
    [string]$PolicyPath = (Join-Path $PSScriptRoot 'budgets.json'),
    [string]$ProfilesDirectory = (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'My Games\Starfield\SFSE\OSF\profiles')
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$policy = Get-Content -LiteralPath $PolicyPath -Raw | ConvertFrom-Json -AsHashtable
if ($Scenario -cnotmatch '^[a-z0-9-]+$' -or -not $policy.scenarios.Contains($Scenario)) { throw "Unknown scenario '$Scenario'." }
$out = Join-Path $Directory "$Scenario.stats.json"
if (Test-Path -LiteralPath $out) { throw "$out already exists. Choose a fresh run directory for another repetition." }
$null = [IO.Directory]::CreateDirectory([IO.Path]::GetFullPath($Directory))
$send = Join-Path $PSScriptRoot 'Invoke-Profiler.ps1'
$connection = @{ Directory = $ProfilesDirectory; Focus = $Focus; PassThru = $true }
Write-Host $policy.scenarios[$Scenario].workload
$original = & $send -Command status @connection
$autoDump = if ($original.autoDump) { 'on' } else { 'off' }
if ($Scenario -ceq 'startup' -and ($original.mode -cne 'stats' -or $original.lastDump -or $original.label -cne 'session')) {
    throw 'Startup requires the initial stats window on a fresh game launch.'
}
try {
    if ($Scenario -ceq 'startup') {
        $null = & $send -Command status -AutoDump off @connection
    } else {
        $null = & $send -Command start -Mode stats -AutoDump off -Label $Scenario @connection
    }
    $elapsed = [Diagnostics.Stopwatch]::StartNew()
    if ($Workload) { & $Workload | Out-Host }
    $remaining = $Seconds * 1000 - $elapsed.ElapsedMilliseconds
    if ($remaining -gt 0) { Start-Sleep -Milliseconds $remaining }
    $finished = & $send -Command dump -Label $Scenario @connection
    [IO.File]::Copy($finished.lastDump.stats, [IO.Path]::GetFullPath($out), $false)
} finally {
    # The caller owns the game and capture mode. Leave it in its original mode with auto-dumps restored.
    if ($original.mode -eq 'off') {
        $null = & $send -Command stop -AutoDump $autoDump @connection
    } elseif ($original.mode -eq 'trace') {
        $null = & $send -Command start -Mode trace -Label $original.label -AutoDump $autoDump @connection
    } else {
        $null = & $send -Command status -AutoDump $autoDump @connection
    }
}
& (Join-Path $PSScriptRoot 'Test-ProfileBudget.ps1') -Directory $Directory -PolicyPath $PolicyPath -Scenario $Scenario
