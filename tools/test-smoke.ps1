#requires -Version 7.2
<#
.SYNOPSIS
Build and exercise OSF Animation; retain JSON, Markdown, JUnit, logs and archives.
.DESCRIPTION
Offline by default. -RunGame -Interactive adds the sibling harness's owned, disposable game
scenario. Neither mode deploys to the ordinary development mod. Exit codes:
0 requested checks passed, 1 assertion/build failure, 2 infrastructure blocked.
See docs/internal/SMOKE_TESTING.md for coverage and the remaining acceptance boundaries.
#>
[CmdletBinding()]
param(
    [switch]$RunGame,
    [switch]$PrepareOnly,
    [switch]$Interactive,
    [ValidateSet('Released','Deployed','Isolated')][string]$Hosts = 'Released',
    [string]$AnimationSettingsCandidate = '',
    [switch]$ForceVerification,
    [switch]$Plan,
    [string]$Harness = (Join-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) 'OSF Test Harness'),
    [string]$OutputDirectory = '',
    [ValidateRange(1,64)][int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($RunGame -and $PrepareOnly) { throw '-RunGame and -PrepareOnly are mutually exclusive.' }
if ($Hosts -eq 'Isolated' -and -not $AnimationSettingsCandidate) { throw '[blocked] Isolated hosts require -AnimationSettingsCandidate.' }
if ($Hosts -ne 'Isolated' -and $AnimationSettingsCandidate) { throw '[blocked] AnimationSettingsCandidate requires Isolated hosts.' }
if ($RunGame -and -not $Interactive -and -not $Plan) {
    throw '[blocked] The game suite requires explicit -Interactive for keyboard, mouse and focus control.'
}
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'SmokeBench.ps1')
. (Join-Path $PSScriptRoot 'WorkflowChecks.ps1')
. (Join-Path $repo 'packaging/ReleaseValidation.ps1')
$coverage = @(Get-Content -LiteralPath (Join-Path $repo 'test/smoke/coverage.json') -Raw | ConvertFrom-Json)
$runtimeCases = @(Get-Content -LiteralPath (Join-Path $repo 'test/smoke/runtime-cases.json') -Raw | ConvertFrom-Json)
$suite = Join-Path $Harness 'Test-AnimationRelease.ps1'
$names = @('coverage','bench-contracts','browser-boundary','production-build','native','fixtures','browser','distribution','install-matrix',
    'runtime-preflight','runtime-build','runtime','restore-production-config','source-unchanged')
$unverified = @($coverage | ForEach-Object { "$($_.feature): $($_.gap)" })
if (-not $RunGame) { $unverified = @('In-game assertions skipped. Use -RunGame with the local OSF Test Harness.') + $unverified }
if ($Plan) {
    [ordered]@{ stages=$names; prepareOnly=[bool]$PrepareOnly; jobs=$Jobs; runGame=[bool]$RunGame; interactive=[bool]$Interactive; hosts=$Hosts; runtimeCases=$runtimeCases; coverage=$coverage;
        animationSettingsCandidate=$AnimationSettingsCandidate; unverified=$unverified; runtimeRunner=$suite } | ConvertTo-Json -Depth 12
    exit 0
}
$directory = if ($OutputDirectory) { [IO.Path]::GetFullPath($OutputDirectory) } else {
    Join-Path $repo ('build/smoke/' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8))
}
if (Test-Path -LiteralPath $directory) { throw 'Use a new output directory; previous evidence is never overwritten.' }
# Prevent report output becoming a changing part of its own source fingerprint.
$relativeOutput = [IO.Path]::GetRelativePath($repo, $directory)
if (-not $relativeOutput.StartsWith('..') -and -not [IO.Path]::IsPathRooted($relativeOutput) -and
    $relativeOutput -notmatch '^build[\\/]smoke([\\/]|$)') {
    throw 'Inside the repository, output must live under build/smoke. External output directories are also supported.'
}
[IO.Directory]::CreateDirectory($directory) | Out-Null
$report = [ordered]@{
    startedUtc=[DateTime]::UtcNow.ToString('o'); finishedUtc=$null; outcome='running'
    scope=$(if ($RunGame) { 'offline+runtime' } elseif ($PrepareOnly) { 'offline+prepare' } else { 'offline' }); completeAutomatedSuite=$false; automatedPassed=$false
    source=$null; runtime=$null; productionDllSha256=$null; productionBrowserDllSha256=$null; runtimeDllSha256=$null; hosts=$Hosts
    runtimeCases=@($runtimeCases | ForEach-Object { @{name=$_;status='not-run';message='No live result from this invocation.'} })
    nativeCases=@(); browserCases=@(); browserTestReport=$null
    coverage=$coverage; unverified=$unverified
    stages=@($names | ForEach-Object { [ordered]@{ name=$_; status='not-run'; seconds=0; message=''; log=$null } })
}
$exitCode = 2
$lock = $null
$preparationLock = $null
$identity = $null
$oldMods = $env:XSE_SF_MODS_PATH
$oldGame = $env:XSE_SF_GAME_PATH
$productionMods = Join-Path $directory 'production'
$productionMod = Join-Path $productionMods 'OSF Animation'
$runtimeMods = Join-Path $directory 'runtime-staging'
$runtimeMod = Join-Path $runtimeMods 'OSF Animation'
$fixtureMod = Join-Path $repo ('build/smoke-fixtures/' + [guid]::NewGuid().ToString('N'))

function Get-Stage([string]$Name) { @($report.stages | Where-Object name -eq $Name)[0] }
function Test-StagesPassed([string[]]$Dependencies) {
    @($Dependencies | Where-Object { (Get-Stage $_).status -ne 'passed' }).Count -eq 0
}
function Invoke-SmokeStage([string]$Name, [scriptblock]$Body, [string[]]$Dependencies = @()) {
    $script:stage = Get-Stage $Name
    if (-not (Test-StagesPassed $Dependencies)) {
        $script:stage.message = 'Prerequisite did not pass: ' + ($Dependencies -join ', ')
        Save-SmokeReport $report $directory
        return
    }
    $script:stage.status = 'running'
    $watch = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "Smoke bench: $Name"
    Save-SmokeReport $report $directory
    try { & $Body; $script:stage.status = 'passed' }
    catch {
        $script:stage.status = if ($_.Exception.Message.StartsWith('[failed]')) { 'failed' } else { 'blocked' }
        $script:stage.message = $_.Exception.Message
        Write-Warning "$Name`: $($_.Exception.Message)"
    } finally {
        $script:stage.seconds = [Math]::Round($watch.Elapsed.TotalSeconds, 3)
        Set-SmokeUnverifiedCases $report $script:stage
        Save-SmokeReport $report $directory
    }
}
function Invoke-SmokeCommand([string]$Program, [string[]]$Arguments, [switch]$Runtime) {
    $script:stage.log = Join-Path $directory ($script:stage.name + '.log')
    if (-not (Get-Command $Program -ErrorAction SilentlyContinue)) { throw "[blocked] Missing command: $Program" }
    & $Program @Arguments 2>&1 | Tee-Object -FilePath $script:stage.log -Append | Out-Host
    if ($LASTEXITCODE) {
        $kind = if ($Runtime -and $LASTEXITCODE -eq 2) { 'blocked' } else { 'failed' }
        throw "[$kind] $Program returned $LASTEXITCODE; see $($script:stage.log)"
    }
}
Push-Location $repo
try {
    [IO.Directory]::CreateDirectory((Join-Path $repo 'build')) | Out-Null
    if ($PrepareOnly) {
        $state = Join-Path $Harness 'state'
        [IO.Directory]::CreateDirectory($state) | Out-Null
        $preparationLock = [IO.File]::Open((Join-Path $state 'runner.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    }
    $lock = [IO.File]::Open((Join-Path $repo 'build/smoke.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    $identity = Get-SmokeSourceIdentity $repo
    $identity | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $directory 'source.json')
    $report.source = [ordered]@{ revision=$identity.revision; sha256=$identity.sha256; dirty=$identity.dirty }
    Invoke-SmokeStage 'coverage' {
        $targets = @(Get-SmokeNativeTargets $repo)
        Test-SmokeCoverage $coverage $targets $runtimeCases
        Test-SmokeCaseInventory $repo $runtimeCases
        $script:stage.message = "$($targets.Count) native suites; $($runtimeCases.Count) game assertions; $($coverage.Count) feature areas"
    }
    Invoke-SmokeStage 'bench-contracts' {
        $script:stage.log = Join-Path $directory 'bench-contracts.log'
        Invoke-AnimationContractChecks $repo $Harness ([bool]($RunGame -or $PrepareOnly)) $script:stage.log -Force:$ForceVerification
    }
    Invoke-SmokeStage 'browser-boundary' {
        Invoke-SmokeCommand 'pwsh' @('-NoProfile','-File',(Join-Path $PSScriptRoot 'Test-BrowserBoundary.ps1'))
        $script:stage.message = 'Browser and engine isolation checks passed'
    }
    Invoke-SmokeStage 'production-build' {
        $env:XSE_SF_MODS_PATH = $productionMods
        $env:XSE_SF_GAME_PATH = $null
        Invoke-SmokeCommand 'xmake' @('f','-y','-p','windows','-a','x64','-m','releasedbg','-o','build','--animation_smoke=n','--profiling=n')
        Invoke-SmokeCommand 'xmake' @('build','-y',"-j$Jobs",'OSF Animation')
        Invoke-SmokeCommand 'xmake' @('install','-y','-o',$productionMod,'OSF Animation')
        $report.productionDllSha256 = (Get-FileHash -LiteralPath (Join-Path $productionMod 'SFSE/Plugins/OSF Animation.dll')).Hash
        Write-ReleaseBuildReceipt $repo 'engine' $identity
        $script:stage.message = 'releasedbg production DLL built and installed to private staging'
    }
    Invoke-SmokeStage 'native' {
        try { Invoke-SmokeCommand 'xmake' @('test',"-j$Jobs",'-v') }
        finally {
            if ($script:stage.log -and (Test-Path -LiteralPath $script:stage.log)) {
                $report.nativeCases = @(Read-SmokeNativeCases (Get-Content -LiteralPath $script:stage.log -Raw))
            }
        }
        Test-SmokeNativeCases (Get-Content -LiteralPath $script:stage.log -Raw) @(Get-SmokeNativeTargets $repo)
        $script:stage.message = "$($report.nativeCases.Count) executed native suites; identities and results verified"
    } @('coverage','production-build')
    Invoke-SmokeStage 'fixtures' {
        Invoke-SmokeCommand 'pwsh' @('-NoProfile','-File',(Join-Path $PSScriptRoot 'BuildSmokeFixtures.ps1'),'-OutputRoot',$fixtureMod)
        Invoke-SmokeCommand 'xmake' @('build','-y',"-j$Jobs",'osf-import-test')
        foreach ($asset in @('head.gltf','head.glb','head-gzip.glb')) {
            Invoke-SmokeCommand 'xmake' @('run','osf-import-test',(Join-Path $fixtureMod "OSF/Smoke/$asset"),'smoke')
        }
        $script:stage.message='Live GLTF/GLB/gzip fixtures decoded and sampled; private Papyrus compiled'
    } @('production-build')
    Invoke-SmokeStage 'browser' {
        $report.browserTestReport = Join-Path $directory 'browser-tests.json'
        $browserStarted = [DateTimeOffset]::UtcNow
        $ui = Join-Path $repo 'extensions/browser/ui'
        try {
            Invoke-SmokeCommand 'pwsh' @('-NoProfile','-File',(Join-Path $PSScriptRoot 'BuildBrowserAddon.ps1'),'-NoDeploy','-TestReport',$report.browserTestReport,'-Jobs',"$Jobs")
        } finally {
            if (Test-Path -LiteralPath $report.browserTestReport) {
                $browserReceipt = Get-Content -LiteralPath $report.browserTestReport -Raw | ConvertFrom-Json
                $report.browserCases = @(Read-SmokeBrowserCases $browserReceipt $ui)
            }
        }
        $files = @(Get-ChildItem -LiteralPath (Join-Path $ui 'tests') -Recurse -File |
            Where-Object Name -Match '\.test\.tsx?$' | ForEach-Object { [IO.Path]::GetRelativePath($ui,$_.FullName).Replace('\','/') })
        Test-SmokeBrowserReceipt $browserReceipt $ui $files $browserStarted
        $report.productionBrowserDllSha256 = (Get-FileHash -LiteralPath (Join-Path $repo 'build/windows/x64/releasedbg/OSF Animation Browser.dll')).Hash
        $script:stage.message = "$($report.browserCases.Count) browser assertions, verified dependency install, typecheck, and production build"
    }
    Invoke-SmokeStage 'distribution' {
        $archives = Join-Path $directory 'archives'
        Invoke-SmokeCommand 'pwsh' @('-NoProfile','-File',(Join-Path $repo 'packaging/build-archive.ps1'),'-SkipBuild','-OutDir',$archives)
        Test-SmokeArchives $archives $report.productionDllSha256 $report.productionBrowserDllSha256
        Get-ChildItem -LiteralPath $archives -Filter '*.zip' -File | Get-FileHash |
            Select-Object Path,Hash | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory 'archive-hashes.json')
        $script:stage.message = 'Unified release ZIP contents verified; engine and browser production DLL hashes match'
    } @('production-build','browser')
    Invoke-SmokeStage 'install-matrix' {
        $results = @(Test-SmokeInstall (Join-Path $directory 'archives') (Join-Path $directory 'disposable-installs'))
        $results | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $directory 'install-matrix.json')
        $script:stage.message = 'Five FOMOD combinations installed twice; payload hashes and retained user/other-mod files verified'
    } @('distribution')
    if ($RunGame -or $PrepareOnly) {
        Invoke-SmokeStage 'runtime-preflight' {
            if (-not (Test-Path -LiteralPath $suite)) { throw '[blocked] Animation runtime harness is missing; pass -Harness.' }
            $planText = & pwsh -NoProfile -File $suite -Plan -AnimationProject $repo
            if ($LASTEXITCODE) { throw '[blocked] Could not read the runtime harness plan.' }
            $runtimePlan = $planText | ConvertFrom-Json
            Test-SmokeHarnessPlan $runtimePlan $runtimeCases $Hosts
            $runtimePlan | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $directory 'runtime-plan.json')
            $script:stage.message = 'Harness protocol, host selection, external actions and case inventory agree'
        }
        Invoke-SmokeStage 'runtime-build' {
            if (-not (Test-Path -LiteralPath $suite)) { throw '[blocked] Animation runtime harness is missing; pass -Harness.' }
            $env:XSE_SF_MODS_PATH = $runtimeMods
            # Separate output keeps instrumented builds out of build/windows, which the packager uses.
            Invoke-SmokeCommand 'xmake' @('f','-y','-p','windows','-a','x64','-m','releasedbg','-o','build/smoke-native','--animation_smoke=y','--profiling=n')
            Invoke-SmokeCommand 'xmake' @('-y',"-j$Jobs")
            Invoke-SmokeCommand 'xmake' @('install','-y','-o',$runtimeMod,'OSF Animation')
            # The harness accepts one private staged mod root. Include the independently built addon DLL.
            Copy-Item -LiteralPath (Join-Path $repo 'build/smoke-native/windows/x64/releasedbg/OSF Animation Browser.dll') -Destination (Join-Path $runtimeMod 'SFSE/Plugins') -Force
            Copy-Item -LiteralPath (Join-Path $repo 'extensions/browser/dist/SFSE/Plugins/OSF/Settings/schemas/osf.animation.browser.json') -Destination (Join-Path $runtimeMod 'SFSE/Plugins/OSF/Settings/schemas') -Force
            Stage-SmokeBrowser $repo $runtimeMod
            Copy-Item -LiteralPath (Join-Path $repo 'test/smoke/data/OSF') -Destination $runtimeMod -Recurse -Force
            Copy-Item -Path (Join-Path $fixtureMod '*') -Destination $runtimeMod -Recurse -Force
            $report.runtimeDllSha256 = (Get-FileHash -LiteralPath (Join-Path $runtimeMod 'SFSE/Plugins/OSF Animation.dll')).Hash
            @(Get-ChildItem -LiteralPath $runtimeMod -Recurse -File | ForEach-Object {
                @{path=[IO.Path]::GetRelativePath($runtimeMod,$_.FullName);sha256=(Get-FileHash -LiteralPath $_.FullName).Hash}
            }) | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'runtime-files.json') -Encoding utf8NoBOM
        } @('coverage','bench-contracts','browser-boundary','production-build','native','fixtures','browser','distribution','install-matrix','runtime-preflight')
        if ($RunGame) { Invoke-SmokeStage 'runtime' {
            $report.runtime = Join-Path $directory 'runtime-result.json'
            $started = [DateTimeOffset]::UtcNow
            try {
                $runtimeArguments = @('-NoProfile','-File',$suite,'-Interactive','-AnimationProject',$repo,
                    '-StagedModRoot',$runtimeMod,'-SourceHash',$identity.sha256,'-ResultPath',$report.runtime,'-Hosts',$Hosts)
                if ($AnimationSettingsCandidate) { $runtimeArguments += @('-AnimationSettingsCandidate',$AnimationSettingsCandidate) }
                Invoke-SmokeCommand 'pwsh' $runtimeArguments -Runtime
            } finally {
                if (Test-Path -LiteralPath $report.runtime) {
                    $observed=Get-Content -LiteralPath $report.runtime -Raw | ConvertFrom-Json
                    if ($observed.runtimeCases.Count) { $report.runtimeCases=$observed.runtimeCases }
                }
            }
            $receipt = Get-Content -LiteralPath $report.runtime -Raw | ConvertFrom-Json
            Test-SmokeRuntimeReceipt $receipt $runtimeCases $identity.sha256 $report.runtimeDllSha256 $started ([DateTimeOffset]::UtcNow)
            $script:stage.message = "$($runtimeCases.Count) fresh in-game assertions passed"
        } @('runtime-build') } else {
            (Get-Stage 'runtime').message = 'Prepared only; no game process or MO2 staging requested.'
        }
    } else {
        (Get-Stage 'runtime-preflight').message = 'Use -RunGame to check the runtime harness protocol.'
        (Get-Stage 'runtime-build').message = 'Use -RunGame to build the isolated test DLL.'
        (Get-Stage 'runtime').message = 'Use -RunGame for owned disposable game scenarios.'
    }
} catch {
    $report.unverified += $_.Exception.Message
    (Get-Stage 'source-unchanged').status = 'blocked'
    (Get-Stage 'source-unchanged').message = $_.Exception.Message
    Write-Warning $_.Exception.Message
} finally {
    if ($lock) {
        Invoke-SmokeStage 'restore-production-config' {
            $env:XSE_SF_MODS_PATH = $oldMods
            $env:XSE_SF_GAME_PATH = $oldGame
            Invoke-SmokeCommand 'xmake' @('f','-y','-p','windows','-a','x64','-m','releasedbg','-o','build','--animation_smoke=n','--profiling=n')
        }
        if ($identity) {
            Invoke-SmokeStage 'source-unchanged' {
                if ((Get-SmokeSourceIdentity $repo).sha256 -cne $identity.sha256) {
                    throw '[blocked] Source changed during the bench; rerun against fixed content.'
                }
            }
        }
    }
    $env:XSE_SF_MODS_PATH = $oldMods
    $env:XSE_SF_GAME_PATH = $oldGame
    $required = if ($RunGame) { $names } elseif ($PrepareOnly) { @($names | Where-Object { $_ -ne 'runtime' }) } else { @($names | Where-Object { $_ -notin @('runtime-preflight','runtime-build','runtime') }) }
    $exitCode = if (@($report.stages | Where-Object status -eq 'failed').Count) { 1 }
        elseif (@($report.stages | Where-Object { $_.name -in $required -and $_.status -ne 'passed' }).Count) { 2 } else { 0 }
    $report.automatedPassed = $exitCode -eq 0
    $report.completeAutomatedSuite = $report.automatedPassed -and [bool]$RunGame
    $report.outcome = if ($exitCode -eq 2) { 'blocked' } elseif ($exitCode -eq 1) { 'failed' }
        elseif ($RunGame) { 'automated-passed-acceptance-gaps-open' } elseif ($PrepareOnly) { 'prepared-not-run' } else { 'offline-passed' }
    $report.finishedUtc = [DateTime]::UtcNow.ToString('o')
    Save-SmokeReport $report $directory
    if ($lock) { $lock.Dispose() }
    if ($preparationLock) { $preparationLock.Dispose() }
    Pop-Location
    Write-Host "Smoke report: $(Join-Path $directory 'report.md')"
}
exit $exitCode
