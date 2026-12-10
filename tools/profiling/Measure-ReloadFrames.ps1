#requires -Version 7.2
<#
.SYNOPSIS
  Measure complete game frames intersecting one explicit reload, including frame gaps.
.EXAMPLE
  .\Measure-ReloadFrames.ps1 -TracePath catalog.trace.json.gz -LegacySynchronousScope -MaxFrameMs 33.33
#>
[CmdletBinding(DefaultParameterSetName='Stats')]
param(
    [Parameter(Mandatory,ParameterSetName='Stats')][Collections.IDictionary]$Window,
    [Parameter(Mandatory,ParameterSetName='Stats')]$Frequency,
    [Parameter(Mandatory,ParameterSetName='Trace')][string]$TracePath,
    [Parameter(ParameterSetName='Trace')][switch]$LegacySynchronousScope,
    [ValidateRange(0.001,60000)][double]$MaxFrameMs
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Read-Tick($Value) {
    if ($Value -isnot [ValueType] -or $Value -is [bool] -or $Value -lt 0 -or
        ![double]::IsFinite([double]$Value) -or $Value -ne [Math]::Truncate([double]$Value) -or
        $Value -gt 9007199254740991) { throw 'Invalid reload frame clock value.' }
    return [long]$Value
}
if ($PSCmdlet.ParameterSetName -eq 'Trace') {
    $stream = [IO.File]::OpenRead((Resolve-Path -LiteralPath $TracePath))
    try {
        $gzip = [IO.Compression.GZipStream]::new($stream, [IO.Compression.CompressionMode]::Decompress)
        $reader = [IO.StreamReader]::new($gzip)
        try { $trace = $reader.ReadToEnd() | ConvertFrom-Json -AsHashtable } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
    $meta = $trace.otherData
    if ($meta.plugin -cne 'OSF Animation' -or $meta.mode -cne 'trace' -or $meta.label -cne 'catalog' -or
        $meta.build -cne 'OSFAnimationProfilingBuild' -or $meta.buildId -cnotmatch '^[0-9a-f]{32}-[0-9]+$' -or
        $meta.threads.Count -lt 1) { throw 'Expected a catalog trace from an identified profiling build.' }
    foreach ($thread in $meta.threads.Values) {
        if ($thread.wrapped -or (Read-Tick $thread.torn) -gt 0) { throw 'Incomplete reload trace events.' }
    }
    $Frequency = 1000000000L  # Trace timestamps are microseconds with three fraction digits.
    $begins = @($trace.traceEvents | Where-Object { $_.ph -ceq 'i' -and $_.name -ceq 'mark: Registry.Reload.Begin' })
    $ends = @($trace.traceEvents | Where-Object { $_.ph -ceq 'i' -and $_.name -ceq 'mark: Registry.Reload.End' })
    if ($LegacySynchronousScope) {
        if ($begins.Count -or $ends.Count) { throw 'A marked trace must use its completion markers.' }
        $spans = @($trace.traceEvents | Where-Object { $_.ph -ceq 'X' -and $_.name -ceq 'Registry.ReloadAll' })
        if ($spans.Count -ne 1) { throw 'Expected one synchronous historical Registry.ReloadAll scope.' }
        $begin = [long][Math]::Round($spans[0].ts * 1000)
        $end = $begin + [long][Math]::Round($spans[0].dur * 1000)
    } else {
        if ($begins.Count -ne 1 -or $ends.Count -ne 1) { throw 'Expected one reload begin and one completion marker.' }
        $begin = [long][Math]::Round($begins[0].ts * 1000)
        $end = [long][Math]::Round($ends[0].ts * 1000)
    }
    $frames = foreach ($event in $trace.traceEvents) {
        if ($event.ph -cne 'X' -or $event.tid -ne 0 -or $event.name -notmatch '^Frame #(\d+)$') { continue }
        $at = [long][Math]::Round($event.ts * 1000)
        $to = $at + [long][Math]::Round($event.dur * 1000)
        if ($at -lt $end -and $to -gt $begin) { @{ index = [long]$Matches[1]; begin = $at; end = $to } }
    }
    $Window = @{ begins = @($begin); ends = @($end); frames = @($frames) }
}
$rate = Read-Tick $Frequency
if (!$rate -or $Window.begins -isnot [array] -or $Window.ends -isnot [array] -or
    $Window.begins.Length -ne 1 -or $Window.ends.Length -ne 1) { throw 'Expected one reload begin and one completion marker.' }
$begin = Read-Tick $Window.begins[0]
$end = Read-Tick $Window.ends[0]
if ($begin -ge $end -or $Window.frames -isnot [array] -or !$Window.frames.Length) { throw 'Reload interval has no complete frame coverage.' }
$lastIndex = -1L
$lastEnd = 0L
$worst = 0L
$worstIndex = -1L
foreach ($frame in $Window.frames) {
    $at = Read-Tick $frame.begin
    $to = Read-Tick $frame.end
    $index = Read-Tick $frame.index
    if ($to -le $at -or $at -ge $end -or $to -le $begin -or
        ($lastIndex -lt 0 -and $at -gt $begin) -or
        ($lastIndex -ge 0 -and ($at -ne $lastEnd -or $index -ne $lastIndex + 1))) {
        throw 'Reload interval has missing, discontinuous or non-overlapping frame coverage.'
    }
    if ($to - $at -gt $worst) { $worst = $to - $at; $worstIndex = $index }
    $lastEnd = $to
    $lastIndex = $index
}
if ($lastEnd -lt $end) { throw 'Reload completion falls outside finalized frame coverage.' }
$ms = $worst * 1000.0 / $rate
if ($PSBoundParameters.ContainsKey('MaxFrameMs') -and $ms -gt $MaxFrameMs) {
    throw "Reload.maxWallFrameMs measured $ms on frame #$worstIndex, exceeds $MaxFrameMs."
}
[pscustomobject]@{ maxWallFrameMs = $ms; worstFrame = $worstIndex; frames = $Window.frames.Length; durationMs = ($end - $begin) * 1000.0 / $rate }
