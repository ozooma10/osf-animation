#requires -Version 7.2
<#
.SYNOPSIS
  Evaluate live OSF Animation stats windows against scenario-specific performance budgets.
.DESCRIPTION
  The default checks every scenario. A partial run requires -Scenario. Each run directory
  contains one <scenario>.stats.json per selected scenario, labelled with that scenario.
  -ReportPath writes machine-readable results even when coverage or a budget fails.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Directory,
    [string[]]$Scenario,
    [string]$BaselineDirectory,
    [string]$PolicyPath = (Join-Path $PSScriptRoot 'budgets.json'),
    [string]$ReportPath
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Read-JsonObject([string]$Path) {
    $value = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable
    if ($value -isnot [System.Collections.IDictionary]) { throw "Expected a JSON object in $Path" }
    return $value
}

# PowerShell normally coerces null, booleans and numeric strings to numbers.
# Missing profiler data must never become a measured zero.
function Read-Number($Object, [string]$Field, [switch]$Integer) {
    $value = $Object[$Field]
    if ($value -isnot [ValueType] -or $value -is [bool] -or $value -is [DateTime] -or
        -not [double]::IsFinite([double]$value) -or $value -lt 0 -or
        ($Integer -and $value -ne [math]::Truncate([double]$value))) {
        throw "Missing or invalid numeric field '$Field'."
    }
    return [double]$value
}

function Measure-Window([string]$Path, [string]$Name, $Rule) {
    $stats = Read-JsonObject $Path
    if ((Read-Number $stats 'schema' -Integer) -ne 1 -or $stats.plugin -cne 'OSF Animation' -or
        $stats.build -cne 'OSFAnimationProfilingBuild' -or $stats.mode -cne 'stats' -or $stats.label -cne $Name) {
        throw "Expected a schema-1 OSF profiling build, stats mode and label '$Name'."
    }
    foreach ($id in 'dllVersion','gameVersion','buildId') {
        if ($stats[$id] -isnot [string] -or [string]::IsNullOrWhiteSpace($stats[$id]) -or $stats[$id] -ieq 'unknown') {
            throw "Missing profiler identity '$id'."
        }
    }
    if ($stats.buildId -cnotmatch '^[0-9a-f]{32}-[0-9]+$') { throw 'Invalid buildId (expected the loaded CodeView GUID and age).' }
    foreach ($field in 'droppedDescs','droppedThreads') {
        if ((Read-Number $stats.capture $field -Integer) -gt 0) { throw "Incomplete capture: $field is nonzero." }
    }
    $frames = Read-Number $stats.frames 'count' -Integer
    $records = Read-Number $stats.frames 'records' -Integer
    $gaps = Read-Number $stats.frames 'gaps' -Integer
    $samples = Read-Number $stats.frames 'osfSamples' -Integer
    if ($frames + $gaps -ne $records -or $samples -gt $frames -or $samples -lt $Rule.minFrames -or
        $samples -lt 0.95 * $frames) {
        throw "Insufficient or inconsistent frame evidence: $samples finalized OSF samples, $frames timed frames, $gaps gaps, $records total; need $($Rule.minFrames) samples and 95% finalization."
    }
    if ($Rule.Contains('maxGaps') -and $gaps -gt (Read-Number $Rule 'maxGaps' -Integer)) {
        throw "Recorded $gaps frame gap(s) over 250 ms; allowed $($Rule.maxGaps)."
    }
    $p95 = Read-Number $stats.frames.osfMsPerFrame 'p95'
    $p99 = Read-Number $stats.frames.osfMsPerFrame 'p99'
    if ($p95 -le 0 -or $p99 -lt $p95) { throw 'OSF frame percentiles are empty or out of order.' }
    $metrics = [ordered]@{ 'OSF.p95Ms' = $p95; 'OSF.p99Ms' = $p99 }
    $limits = [ordered]@{ 'OSF.p95Ms' = $Rule.p95Ms; 'OSF.p99Ms' = $Rule.p99Ms }
    $reload = $null
    if ($Rule.Contains('maxReloadFrameMs')) {
        if ($stats['reloadWindow'] -isnot [Collections.IDictionary]) { throw 'Missing reload interval and wall-frame evidence.' }
        $reload = & "$PSScriptRoot/Measure-ReloadFrames.ps1" -Window $stats.reloadWindow -Frequency $stats.capture.qpcFrequency
        $metrics['Reload.maxWallFrameMs'] = $reload.maxWallFrameMs
        $limits['Reload.maxWallFrameMs'] = Read-Number $Rule 'maxReloadFrameMs'
    }
    $byName = @{}
    foreach ($scope in $stats.scopes) {
        if ($byName.ContainsKey($scope.name)) { throw "Duplicate scope '$($scope.name)'." }
        $byName[$scope.name] = $scope
    }
    if ($Rule.Contains('activeActors')) {
        $expected = Read-Number $Rule 'activeActors' -Integer
        $gauges = @($stats.counters | Where-Object { $_.name -ceq 'Anim.Maint.ActiveActors' -and $_.kind -ceq 'gauge' })
        if ($gauges.Count -ne 1 -or (Read-Number $gauges[0] 'samples' -Integer) -lt $samples -or
            (Read-Number $gauges[0] 'min' -Integer) -ne $expected -or (Read-Number $gauges[0] 'max' -Integer) -ne $expected) {
            throw "Expected $expected active actor graphs throughout the window."
        }
    }
    $observed = [ordered]@{}
    if ($Rule.Contains('requiredCounters')) {
        if ($Rule.requiredCounters -isnot [array] -or !$Rule.requiredCounters.Length) { throw 'Expected a nonempty requiredCounters list.' }
        foreach ($counterName in $Rule.requiredCounters) {
            $matchesByName = @($stats.counters | Where-Object { $_.name -ceq $counterName -and $_.kind -ceq 'counter' })
            if ($matchesByName.Count -ne 1) { throw "Required counter '$counterName' is missing or ambiguous." }
            $total = Read-Number $matchesByName[0] 'total' -Integer
            if ($total -lt 1) { throw "Required counter '$counterName' recorded zero completed work." }
            $observed.Add($counterName, $total)
        }
    }
    foreach ($scopeName in $Rule['absentScopes']) {
        if ($byName.ContainsKey($scopeName)) { throw "Unexpected active scope '$scopeName'." }
    }
    foreach ($scopeName in $Rule.scopes.Keys) {
        $scope = $byName[$scopeName]
        if (-not $scope -or (Read-Number $scope 'count' -Integer) -lt 1) { throw "Required scope '$scopeName' was not exercised." }
        foreach ($field in $Rule.scopes[$scopeName].Keys) {
            $key = "$scopeName.$field"
            $limits[$key] = Read-Number $Rule.scopes[$scopeName] $field
            $metrics[$key] = switch -CaseSensitive ($field) {
                'minCallsPerFrame' { $scope.count / $records }
                'maxMeanMs' { (Read-Number $scope 'meanNs') / 1e6 }
                'maxMs' { (Read-Number $scope 'maxNs') / 1e6 }
                'maxAllocsPerCall' { (Read-Number $scope 'allocs' -Integer) / $scope.count }
                default { throw "Unknown budget '$field' for $scopeName." }
            }
        }
    }
    return [ordered]@{ gameVersion = $stats.gameVersion; dllVersion = $stats.dllVersion; buildId = $stats.buildId; samples = $samples
        gaps = $gaps; metrics = $metrics; limits = $limits; counters = $observed; reload = $reload }
}

$policy = Read-JsonObject $PolicyPath
if ((Read-Number $policy 'schema' -Integer) -ne 1 -or $policy.scenarios.Count -eq 0) { throw 'Expected a nonempty schema-1 budget policy.' }
$regressionPercent = Read-Number $policy 'regressionPercent'
$regressionFloor = Read-Number $policy 'regressionFloorMs'
$names = if ($Scenario) { $Scenario } else { $policy.scenarios.Keys }
if (@($names | Sort-Object -Unique).Count -ne @($names).Count) { throw 'Duplicate selected scenarios.' }
$results = [Collections.Generic.List[object]]::new()
$versions = @{}
foreach ($name in $names) {
    if ($name -cnotmatch '^[a-z0-9-]+$' -or -not $policy.scenarios.Contains($name)) { throw "Unknown scenario '$name'." }
    $rule = $policy.scenarios[$name]
    $problems = [Collections.Generic.List[string]]::new()
    $file = Join-Path $Directory "$name.stats.json"
    $row = [ordered]@{ scenario = $name; capture = $file; measurements = $null; baseline = $null; limits = $null; failures = $problems }
    try {
        foreach ($field in $rule.Keys) {
            if ($field -cnotin @('workload','minFrames','p95Ms','p99Ms','maxGaps','maxReloadFrameMs','activeActors','scopes','absentScopes','requiredCounters')) {
                throw "Unknown scenario policy field '$field'."
            }
        }
        if ((Read-Number $rule 'minFrames' -Integer) -lt 1 -or (Read-Number $rule 'p95Ms') -le 0 -or
            (Read-Number $rule 'p99Ms') -lt $rule.p95Ms -or $rule.scopes.Count -eq 0) { throw 'Invalid scenario policy.' }
        $candidate = Measure-Window $file $name $rule
        $row.measurements = $candidate.metrics
        $row.limits = $candidate.limits
        $row.samples = $candidate.samples
        $row.gaps = $candidate.gaps
        $row.counters = $candidate.counters
        if ($candidate.reload) { $row.reload = $candidate.reload }
        $row.gameVersion = $candidate.gameVersion
        $row.dllVersion = $candidate.dllVersion
        $row.buildId = $candidate.buildId
        $baseline = $null
        if ($BaselineDirectory) {
            $refFile = Join-Path $BaselineDirectory "$name.stats.json"
            if ([IO.Path]::GetFullPath($refFile) -eq [IO.Path]::GetFullPath($file)) { throw 'Baseline and candidate are the same file.' }
            $baseline = Measure-Window $refFile $name $rule
            $row.baseline = $baseline.metrics
            $row.baselineBuildId = $baseline.buildId
            $row.baselineCounters = $baseline.counters
            if ($candidate.gameVersion -cne $baseline.gameVersion) { throw "Baseline used a different game version ($($baseline.gameVersion))." }
        }
        foreach ($source in @(@{ key = 'candidate'; window = $candidate }, @{ key = 'baseline'; window = $baseline })) {
            if (-not $source.window) { continue }
            $version = "$($source.window.gameVersion) / $($source.window.dllVersion) / $($source.window.buildId)"
            if ($versions.ContainsKey($source.key) -and $versions[$source.key] -cne $version) {
                throw "Mixed game versions or DLL builds in the $($source.key) run ($($versions[$source.key]) vs $version)."
            }
            $versions[$source.key] = $version
        }
        foreach ($key in $candidate.metrics.Keys) {
            $actual = $candidate.metrics[$key]
            $limit = $candidate.limits[$key]
            if ($key.EndsWith('.minCallsPerFrame')) {
                if ($actual -lt $limit) { $problems.Add("$key measured $actual, requires at least $limit.") }
                continue
            }
            if ($actual -gt $limit) { $problems.Add("$key measured $actual, exceeds $limit.") }
            if ($baseline -and $key.EndsWith('Ms')) {
                $before = $baseline.metrics[$key]
                $allowed = $before + [Math]::Max($regressionFloor, $before * $regressionPercent / 100)
                if ($actual -gt $allowed) { $problems.Add("$key regressed from $before to $actual ms (limit $allowed ms).") }
            }
        }
    } catch {
        $problems.Add($_.Exception.Message)
    }
    $results.Add($row)
    if ($problems.Count) { Write-Host "FAIL $name - $($problems -join ' ')" }
    else { Write-Host ("PASS {0} - {1} OSF samples; p95 {2:N4} ms, p99 {3:N4} ms" -f $name,$candidate.samples,$candidate.metrics['OSF.p95Ms'],$candidate.metrics['OSF.p99Ms']) }
}
$failed = @($results | Where-Object { $_.failures.Count }).Count
if ($ReportPath) {
    [ordered]@{ policy = (Resolve-Path -LiteralPath $PolicyPath).Path; policySha256 = (Get-FileHash -LiteralPath $PolicyPath).Hash
        directory = $Directory; baselineDirectory = $BaselineDirectory; selected = @($names); passed = $failed -eq 0; results = $results } |
        ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $ReportPath -Encoding utf8NoBOM
}
if ($failed) { throw "$failed of $($results.Count) selected profile budgets failed." }
