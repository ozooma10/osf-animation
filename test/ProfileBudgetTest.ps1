#requires -Version 7.2
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$profiling = Join-Path $PSScriptRoot '../tools/profiling'
$gate = Join-Path $profiling 'Test-ProfileBudget.ps1'
$policy = Get-Content -LiteralPath (Join-Path $profiling 'budgets.json') -Raw | ConvertFrom-Json -AsHashtable
$scratch = Join-Path ([IO.Path]::GetTempPath()) ('osf-profile-budget-' + [guid]::NewGuid().ToString('N'))
$run = [IO.Directory]::CreateDirectory((Join-Path $scratch 'candidate')).FullName
$ref = [IO.Directory]::CreateDirectory((Join-Path $scratch 'baseline')).FullName
$report = Join-Path $scratch 'report.json'
$checks = 0
function New-Stats([string]$Name) {
    $rule = $policy.scenarios[$Name]
    $scopes = foreach ($scopeName in $rule.scopes.Keys) {
        @{ name = $scopeName; count = 8000; allocs = 1; meanNs = 150; maxNs = 300 }
    }
    $counters = @(
        if ($rule.Contains('activeActors')) {
            @{ name = 'Anim.Maint.ActiveActors'; kind = 'gauge'; min = $rule.activeActors; max = $rule.activeActors; samples = 501 }
        }
        foreach ($counterName in $rule['requiredCounters']) { @{ name = $counterName; kind = 'counter'; total = 7000 } }
    )
    $stats = @{
        schema = 1; plugin = 'OSF Animation'; build = 'OSFAnimationProfilingBuild'; dllVersion = '2.0.0.0'
        gameVersion = '1.16.244.0'; buildId = '12345678123412341234123456789abc-1'; label = $Name; mode = 'stats'
        capture = @{ droppedThreads = 0; droppedDescs = 0 }
        frames = @{ count = 501; records = 501; gaps = 0; osfSamples = 500; osfMsPerFrame = @{ p95 = 0.01; p99 = 0.02 } }
        scopes = @($scopes); counters = @($counters)
    }
    if ($rule.Contains('maxReloadFrameMs')) {
        $stats.capture.qpcFrequency = 1000000
        $stats.reloadWindow = @{ begins = @(10000); ends = @(26000); frames = @(
            @{ index = 1; begin = 8000; end = 16000 }, @{ index = 2; begin = 16000; end = 24000 },
            @{ index = 3; begin = 24000; end = 32000 }) }
    }
    return $stats
}
function Save-Stats($Stats, [string]$Folder, [string]$Name) {
    $Stats | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Folder "$Name.stats.json")
}
function Check([bool]$Ok, [string]$Message) {
    if (-not $Ok) { throw $Message }
    $script:checks++
}
function Expect-Failure([string]$Name, [scriptblock]$Edit, [string]$Reason, [switch]$Compare) {
    $stats = New-Stats $Name
    & $Edit $stats
    Save-Stats $stats $run $Name
    $extra = if ($Compare) { @{ BaselineDirectory = $ref } } else { @{} }
    $rejected = $false
    try { & $gate -Directory $run -Scenario $Name -ReportPath $report @extra 6>$null } catch { $rejected = $true }
    $result = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json -AsHashtable
    Check ($rejected -and -not $result.passed -and $result.results[0].failures -match $Reason) "Was not rejected for $Reason."
}
try {
    foreach ($name in $policy.scenarios.Keys) {
        Save-Stats (New-Stats $name) $run $name
        $reference = New-Stats $name
        $reference.buildId = 'abcdef01123412341234123456789abc-1'
        Save-Stats $reference $ref $name
    }
    & $gate -Directory $run -BaselineDirectory $ref -ReportPath $report 6>$null
    $result = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json -AsHashtable
    Check ($result.passed -and $result.results.Count -eq $policy.scenarios.Count) 'Full matrix lost a scenario.'
    Check ($result.results[0].measurements['OSF.p99Ms'] -eq 0.02) 'Report lost raw measurements.'
    Check ($result.results[0].buildId -ne $result.results[0].baselineBuildId -and $result.results[0].baselineBuildId -eq $reference.buildId) 'Report lost DLL build provenance.'
    foreach ($folder in $run,$ref) {
        $original = Get-Content -LiteralPath (Join-Path $folder 'paired.stats.json') -Raw | ConvertFrom-Json -AsHashtable
        $mixed = New-Stats paired
        $mixed.buildId = 'deadbeef123412341234123456789abc-1'
        Save-Stats $mixed $folder paired
        $rejected = $false
        try { & $gate -Directory $run -BaselineDirectory $ref -Scenario idle,paired -ReportPath $report 6>$null } catch { $rejected = $true }
        $result = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json -AsHashtable
        Check ($rejected -and $result.results[1].failures -match 'Mixed game versions or DLL builds') "Mixed DLL builds passed for $folder."
        Save-Stats $original $folder paired
    }
    Expect-Failure idle { param($s) $s.frames.osfMsPerFrame.p99 = 1 } 'OSF.p99Ms measured'
    Expect-Failure paired { param($s) $s.frames.osfMsPerFrame.p95 = 0.08; $s.frames.osfMsPerFrame.p99 = 0.09 } 'regressed' -Compare
    Expect-Failure idle { param($s) $s.mode = 'off' } 'stats mode'
    Expect-Failure idle { param($s) $s.mode = 'trace' } 'stats mode'
    Expect-Failure idle { param($s) $s.label = 'eight-actors' } "label 'idle'"
    Expect-Failure idle { param($s) $s.scopes = @() } 'Required scope'
    Expect-Failure idle { param($s) $s.scopes += @{ name = 'Anim.Compose.StampPose'; count = 1 } } 'Unexpected active scope'
    Expect-Failure idle { param($s) $s.capture.droppedThreads = 1 } 'droppedThreads'
    Expect-Failure idle { param($s) $s.frames.gaps = 1; $s.frames.records++ } 'frame gap'
    Expect-Failure idle { param($s) $s.frames.Remove('osfSamples') } 'osfSamples'
    Expect-Failure idle { param($s) $s.Remove('buildId') } 'buildId'
    Expect-Failure idle { param($s) $s.buildId = $s.dllVersion } 'buildId'
    Expect-Failure idle { param($s) $s.frames.osfSamples = 0 } 'finalized OSF samples'
    Expect-Failure idle { param($s) $s.frames.osfMsPerFrame.p95 = '0.0' } "field 'p95'"
    Expect-Failure paired { param($s) ($s.scopes | Where-Object name -eq 'Anim.Compose.StampPose').allocs = 2500 } 'maxAllocsPerCall measured'
    Expect-Failure paired { param($s) ($s.scopes | Where-Object name -eq 'Anim.Compose.StampPose')['count'] = 1 } 'minCallsPerFrame measured'
    Expect-Failure eight-actors { param($s) $s.counters[0].min = 2 } '8 active actor graphs'
    Expect-Failure scene { param($s) $s.counters = @() } "counter 'Prop.Attached' is missing"
    Expect-Failure first-person { param($s) ($s.counters | Where-Object name -eq 'Anim.FirstPersonPoseApplied').total = 0 } "counter 'Anim.FirstPersonPoseApplied' recorded zero"
    Expect-Failure contact { param($s) ($s.counters | Where-Object name -eq 'Contact.SkinnedVertices').total = 1.1 } "field 'total'"
    Expect-Failure save-load { param($s) ($s.scopes | Where-Object name -eq 'Persist.FormDeleted').allocs = 8000 } 'maxAllocsPerCall measured'
    Expect-Failure catalog { param($s) ($s.scopes | Where-Object name -eq 'Frame.Drain').maxNs = 121000000 } 'Frame.Drain.maxMs measured'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames[-1].end = 152000 } 'Reload.maxWallFrameMs measured 128'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames[-1].end = 450000; $s.frames.gaps++; $s.frames.records++ } 'Reload.maxWallFrameMs measured 426'
    Expect-Failure catalog { param($s) $s.Remove('reloadWindow') } 'Missing reload interval'
    Expect-Failure catalog { param($s) $s.reloadWindow.ends = @() } 'completion marker'
    Expect-Failure catalog { param($s) $s.reloadWindow.begins += 13000 } 'completion marker'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames = @() } 'frame coverage'
    Expect-Failure catalog { param($s) $s.reloadWindow.begins[0] = 6000 } 'discontinuous'
    Expect-Failure catalog { param($s) $s.reloadWindow.ends[0] = 34000 } 'outside finalized frame coverage'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames[1].begin++ } 'discontinuous'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames[1].index++ } 'discontinuous'
    Expect-Failure catalog { param($s) $s.reloadWindow.frames[1].end = '24000' } 'Invalid reload frame clock'
    & {
        # Both adjacent 500 ms frames only touch the marked interval. A worker spans two
        # ordinary frames; its duration alone cannot tell whether either frame hitched.
        $events = @(
            @{ph='X';tid=0;ts=0;dur=500000;name='Frame #5'},
            @{ph='X';tid=0;ts=500000;dur=8000;name='Frame #6'},
            @{ph='X';tid=0;ts=508000;dur=9000;name='Frame #7'},
            @{ph='X';tid=0;ts=517000;dur=500000;name='Frame #8'},
            @{ph='i';tid=1;ts=500000;name='mark: Registry.Reload.Begin'},
            @{ph='X';tid=1;ts=500000;dur=2;name='Registry.ReloadAll'},
            @{ph='i';tid=4;ts=517000;name='mark: Registry.Reload.End'})
        $trace = @{ otherData=@{ plugin='OSF Animation';mode='trace';label='catalog';build='OSFAnimationProfilingBuild'
            buildId='12345678123412341234123456789abc-1';threads=@{ '1'=@{wrapped=$false;torn=0} } }; traceEvents=$events }
        $tracePath = Join-Path $scratch 'catalog.trace.json.gz'
        $writeTrace = {
            $stream = [IO.File]::Create($tracePath)
            $gzip = [IO.Compression.GZipStream]::new($stream,[IO.Compression.CompressionMode]::Compress)
            $out = [IO.StreamWriter]::new($gzip)
            try { $out.Write(($trace | ConvertTo-Json -Depth 8 -Compress)) } finally { $out.Dispose() }
        }
        & $writeTrace
        $measure = Join-Path $profiling 'Measure-ReloadFrames.ps1'
        $matched = & $measure -TracePath $tracePath -MaxFrameMs 33.33
        Check ($matched.frames -eq 2 -and $matched.maxWallFrameMs -eq 9 -and $matched.worstFrame -eq 7) 'Adjacent hitches contaminated the reload interval.'
        $trace.traceEvents[2].dur = 320000
        $trace.traceEvents[3].ts = 828000
        & $writeTrace
        $rejected = $false
        try { & $measure -TracePath $tracePath -MaxFrameMs 33.33 } catch { $rejected = $_.Exception.Message -match 'measured 320' }
        Check $rejected 'A gap frame overlapping asynchronous completion was discarded.'
        $rejected = $false
        try { & $measure -TracePath $tracePath -LegacySynchronousScope } catch { $rejected = $_.Exception.Message -match 'must use its completion markers' }
        Check $rejected 'Legacy analysis could bypass asynchronous completion.'
    }
    Expect-Failure idle { param($s) $s.gameVersion = '1.0' } 'different game version' -Compare
    Remove-Item -LiteralPath (Join-Path $run 'paired.stats.json')
    $failed = $false
    try { & $gate -Directory $run -Scenario paired -ReportPath $report 6>$null } catch { $failed = $true }
    $missing = Get-Content -LiteralPath $report -Raw | ConvertFrom-Json -AsHashtable
    Check ($failed -and -not $missing.passed -and $missing.results[0].failures -match 'paired.stats.json') 'Missing capture passed.'

    # Drive the public capture entry point without changing a game process or MO2 installation.
    $mock = [IO.Directory]::CreateDirectory((Join-Path $scratch 'mock')).FullName
    $collected = Join-Path $scratch 'collected'
    foreach ($file in 'Measure-ProfileScenario.ps1','Test-ProfileBudget.ps1','Measure-ReloadFrames.ps1','budgets.json') {
        Copy-Item -LiteralPath (Join-Path $profiling $file) -Destination $mock
    }
    Save-Stats (New-Stats idle) $mock 'sample'
    @'
param($Command,$Mode,$Label,$AutoDump,$Directory,[switch]$Focus,[switch]$PassThru)
Add-Content -LiteralPath (Join-Path $Directory 'commands.txt') -Value "$Command|$Label|$AutoDump"
return @{ mode = 'trace'; autoDump = $true; label = 'previous'
    lastDump = @{ stats = Join-Path $Directory 'sample.stats.json' } }
'@ | Set-Content -LiteralPath (Join-Path $mock 'Invoke-Profiler.ps1')
    $capture = Join-Path $mock 'Measure-ProfileScenario.ps1'
    $arguments = @{ Directory = $collected; ProfilesDirectory = $mock; Seconds = 1 }
    & $capture -Scenario idle @arguments -Workload { Add-Content (Join-Path $mock 'commands.txt') 'action' } 6>$null
    $commands = Get-Content -LiteralPath (Join-Path $mock 'commands.txt')
    Check (($commands -join ',') -ceq 'status||,start|idle|off,action,dump|idle|,start|previous|on') 'Capture lifecycle or mode restoration changed.'
    $collectedFile = Join-Path $collected 'idle.stats.json'
    Check ((Get-FileHash $collectedFile).Hash -ceq (Get-FileHash (Join-Path $mock 'sample.stats.json')).Hash) 'Capture did not retain the acknowledged dump.'
    $rejected = $false
    try { & $capture -Scenario idle @arguments } catch { $rejected = $_.Exception.Message -like '*already exists*' }
    Check $rejected 'A second capture could overwrite existing evidence.'
    $rejected = $false
    try { & $capture -Scenario paired @arguments -Workload { throw 'workload failed' } 6>$null } catch { $rejected = $_.Exception.Message -eq 'workload failed' }
    $commands = Get-Content -LiteralPath (Join-Path $mock 'commands.txt')
    Check ($rejected -and $commands[-1] -eq 'start|previous|on' -and -not (Test-Path (Join-Path $collected 'paired.stats.json'))) 'Workload failure leaked capture state or published evidence.'
    & {
        . (Join-Path $PSScriptRoot 'profiling/Run-ProfileCaptures.ps1') -LoadFunctionsOnly
        $sourceFile = Join-Path $PSScriptRoot 'profiling/workloads.osf.json'
        $sourceText = [IO.File]::ReadAllText($sourceFile)
        $sourcePack = $sourceText | ConvertFrom-Json -AsHashtable
        $amended = Get-ReloadProofJson $sourceText 'catalog-test' 'profile.reload.catalog-test'
        $amendedPack = $amended | ConvertFrom-Json -AsHashtable
        $newNode = $amendedPack.nodes[-1]
        Check ($amendedPack.nodes.Count -eq $sourcePack.nodes.Count + 1 -and $newNode.id -ceq 'profile.reload.catalog-test' -and
            $newNode.tags.Count -eq 1 -and $newNode.tags[0] -ceq 'catalog-test' -and $newNode.roles.Count -eq 1 -and
            $newNode.stages[0].clips[0] -ceq 'meshes/actors/human/animations/common/cower_idle.af') 'Live reload fixture did not add exactly one identifiable playable solo node.'
        $amendedPack.nodes = @($amendedPack.nodes | Select-Object -SkipLast 1)
        Check (($amendedPack | ConvertTo-Json -Depth 50 -Compress) -ceq ($sourcePack | ConvertTo-Json -Depth 50 -Compress)) 'Reload fixture changed other workload nodes.'
        $rejected = $false
        try { Get-ReloadProofJson $amended 'catalog-test' 'profile.reload.other' } catch { $rejected = $true }
        Check $rejected 'Existing run tags could produce ambiguous content publication evidence.'
        & {
            $script:Run = @{id='proof'}
            $runPath = $scratch
            $fixtureDir = [IO.Directory]::CreateDirectory((Join-Path $scratch 'mounted-proof')).FullName
            $fixtureFile = Join-Path $fixtureDir 'workloads.osf.json'
            Copy-Item -LiteralPath $sourceFile -Destination $fixtureFile
            $engineLog = Join-Path $scratch 'proof-engine.log'
            '[Registry] 951 node(s) loaded from 38 file(s), 0 clip entries, 0 problem(s)' | Set-Content $engineLog
            $CatalogTrace = $false
            function Start-Window([string]$Name) {}
            function Invoke-ConsoleCommand([string]$Command) {
                $live = Get-Content $fixtureFile -Raw | ConvertFrom-Json -AsHashtable
                Check ($live.nodes[-1].id -ceq 'profile.reload.catalog-proof') 'The proof node was absent when reload was issued.'
            }
            function Wait-Papyrus([string]$Pattern) {
                foreach ($line in $paperLines) {
                    $hit = [regex]::Match($line,$Pattern)
                    if ($hit.Success) { return $hit }
                }
                throw 'Missing mocked publication message.'
            }
            function Write-JsonFile([string]$path,$value) { $value | ConvertTo-Json | Set-Content -LiteralPath $path }
            foreach ($case in @(
                @{ before=''; count=952; after='profile.reload.catalog-proof'; pass=$true },
                @{ before=''; count=951; after='profile.reload.catalog-proof'; pass=$false },
                @{ before=''; count=952; after='profile.first'; pass=$false },
                @{ before='profile.reload.catalog-proof'; count=952; after='profile.reload.catalog-proof'; pass=$false }
            )) {
                $paperLines = @("BEFORE|catalog-proof|$($case.before)","RELOAD|catalog-proof|$($case.count)","MATCH|catalog-proof|$($case.after)")
                $accepted = $true
                try { Invoke-CatalogReloadProof } catch { $accepted = $false }
                $receipt = Get-Content "$runPath/reload-publication.json" -Raw | ConvertFrom-Json
                Check ($accepted -eq $case.pass -and $receipt.passed -eq $case.pass -and
                    $receipt.returnedNodes -eq $case.count -and $receipt.baselineNodes -eq 951 -and
                    $receipt.restoredSha256 -ceq (Get-FileHash $sourceFile).Hash -and
                    $receipt.editedSha256 -cne $receipt.initialSha256) 'Publication evidence, rejection, or exact fixture restoration failed.'
            }
        }
        $Workload = @('scene','idle')
        $runPath = $scratch
        $captures = $scratch
        $engineLog = "$scratch/absent-engine.log"
        $paperLog = "$scratch/absent-papyrus.log"
        $script:Session = $null
        $calls = [Collections.Generic.List[string]]::new()
        function Close-RunManager {}
        function Stop-TestGame { $calls.Add('stop') }
        function Start-ProfileGameplay { $calls.Add('start'); $script:Session = @{pid=1} }
        function Save-Window([string]$name) { $calls.Add("dump $name") }
        function Write-JsonFile([string]$path,$value) { $value | ConvertTo-Json | Set-Content -LiteralPath $path }
        Invoke-Workload scene { $script:WindowInProgress = 'scene'; throw 'injected preparation failure' } 3>$null
        Invoke-Workload idle { $calls.Add('idle') }
        $record = Get-Content "$scratch/workload-errors.json" -Raw | ConvertFrom-Json -AsHashtable
        Check ($record['scene'] -ceq 'injected preparation failure' -and $caseErrors.Count -eq 1 -and
            ($calls -join ',') -ceq 'start,dump scene,stop,start,idle') 'A failed live workload lost evidence or prevented an independent case.'
    }
    Write-Host "Profile budget contracts: $checks checks passed."
} finally {
    $resolved = [IO.Path]::GetFullPath($scratch)
    $parent = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath([IO.Path]::GetTempPath()))
    if ([IO.Path]::GetDirectoryName($resolved) -ne $parent -or [IO.Path]::GetFileName($resolved) -notlike 'osf-profile-budget-*') {
        throw 'Unsafe profile test scratch directory.'
    }
    Remove-Item -LiteralPath $resolved -Recurse -Force
}
