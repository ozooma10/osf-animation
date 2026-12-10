# Invoked by tools/profiling/Test-ProfileWorkloads.ps1 after private staging.
param([switch]$LoadFunctionsOnly)
$caseErrors = [ordered]@{}
$script:WindowInProgress = ''
$script:NeedsCleanGame = $true
function Start-Window([string]$Name,[ValidateSet('stats','trace')][string]$Mode='stats') {
    $null = Get-OwnedGame
    & "$toolsDir/Invoke-Profiler.ps1" -Command start -Mode $Mode -Label $Name -AutoDump off
    $script:WindowInProgress = $Name
}
function Save-Window([string]$Name) {
    $null = Get-OwnedGame
    $dump = & "$toolsDir/Invoke-Profiler.ps1" -Command dump -Label $Name -AutoDump off -PassThru
    Copy-Item -LiteralPath $dump.lastDump.stats -Destination "$captures/$Name.stats.json"
    if ($dump.lastDump.trace) { Copy-Item -LiteralPath $dump.lastDump.trace -Destination "$captures/$Name.trace.json.gz" }
    Write-Host "Captured $Name"
}
function Wait-Papyrus([string]$Pattern,[int]$Seconds = 45) {
    $line = Wait-Observed $Pattern {
        if (Test-Path -LiteralPath $paperLog) {
            Get-Content -LiteralPath $paperLog -Tail 100 | Select-String -Pattern $Pattern | Select-Object -Last 1 -ExpandProperty Line
        }
    } { param($value) [bool]$value } $Seconds
    return [regex]::Match($line,$Pattern)
}
function Invoke-SceneWindow([string]$Name,[int]$Count,[string]$Node,[switch]$IncludeStart) {
    Write-Host "Starting $Name"
    $tag = "$($script:Run.id)-$Name"
    $handle = 0
    $finished = $false
    try {
        if ($IncludeStart) { Start-Window $Name }
        $null = Invoke-ConsoleCommand ('cgf "OSFProfileSession.Run" "{0}" {1} "profile.{2}" "{3}"' -f $tag,$Count,$Node,$FirstPersonState)
        $ready = Wait-Papyrus ('READY\|'+[regex]::Escape($tag)+'\|(-?\d+)\|(\d+)')
        $handle = [int]$ready.Groups[1].Value
        if (!$handle -or [int]$ready.Groups[2].Value -ne $Count) { throw "$Name failed to start $Count actors: $($ready.Value)" }
        if ($Name -eq 'camera') {
            $script:AllowInteractive = $true
            try {
                $null = Invoke-Input 'focus'
                $null = Wait-Observed 'camera foreground gameplay' { Get-GameState } {
                    param($s) $s.loaded -and !$s.snapshotStale -and $s.foreground -and $s.pauseRequestCount -eq 0
                } 15
            } finally { $script:AllowInteractive = $false }
        }
        if (!$IncludeStart) { Start-Sleep -Seconds 2; Start-Window $Name }
        if ($Name -eq 'camera') {
            $script:AllowInteractive = $true
            try {
                $null = Invoke-Input 'move' @('--dx','24','--dy','-12')
                Send-Key 0x44 180
                Send-Key 0x52
            } finally { $script:AllowInteractive = $false }
        }
        Start-Sleep -Seconds $WindowSeconds
        if ($Name -eq 'scene') { $null = Wait-Papyrus ('NAVIGATE\|'+[regex]::Escape($tag)+'\|true') }
        if ($IncludeStart) {
            $null = Invoke-ConsoleCommand ('cgf "OSF.StopScene" {0}' -f $handle)
            $null = Wait-Papyrus ('DONE\|'+[regex]::Escape($tag))
            $finished = $true
        }
        Save-Window $Name
        if ($Name -eq 'first-person') {
            $null = Invoke-ConsoleCommand ('cgf "OSFProfileSession.Probe" "{0}" {1}' -f $tag,$handle)
            $probe = Wait-Papyrus ('PROBE\|'+[regex]::Escape($tag)+'\|(-?\d+)\|(true|false)\|(true|false)')
            $state = Get-GameState
            $valid = [int]$probe.Groups[1].Value -ge 0 -and $probe.Groups[2].Value -eq 'true' -and
                ($probe.Groups[3].Value -eq 'true') -eq ($FirstPersonState -eq 'Readied') -and
                $state.loaded -and !$state.snapshotStale -and $state.pauseRequestCount -eq 0
            Write-JsonFile "$runPath/first-person-state.json" @{passed=$valid;probe=$probe.Value;gameplay=$state}
            if (!$valid) { throw "First-person playback failed the post-window check ($($probe.Value))." }
        }
        if ($Name -eq 'camera') {
            Start-Window camera-release
            $null = Invoke-ConsoleCommand ('cgf "OSF.StopScene" {0}' -f $handle)
            $null = Wait-Papyrus ('DONE\|'+[regex]::Escape($tag))
            $finished = $true
            Save-Window camera-release
            $release = Read-JsonFile "$captures/camera-release.stats.json"
            $glide = @($release.scopes | Where-Object { $_.name -ceq 'Camera.ExitGlide' -and $_.count -gt 0 })
            if (!$glide) { throw 'Camera release did not enter the first-person exit glide.' }
        }
    } finally {
        if ($handle -and !$finished) {
            $null = Invoke-ConsoleCommand ('cgf "OSF.StopScene" {0}' -f $handle)
            $null = Wait-Papyrus ('DONE\|'+[regex]::Escape($tag))
        }
    }
}

function Measure-Startup {
    # A separate menu launch keeps Auto Load from entering its reduced loading
    # loop before the frame-hook profiler can acknowledge the boot-complete dump.
    Assert-ManagerClosed
    $listPath = "$script:ProfileRoot/modlist.txt"
    $fullList = [IO.File]::ReadAllLines($listPath)
    $menuList = @($fullList | ForEach-Object {
        if ($_ -ceq ('+'+$script:AutoLoadModName)) { '-'+$script:AutoLoadModName } else { $_ }
    })
    [IO.File]::WriteAllLines($listPath,$menuList,[Text.UTF8Encoding]::new($false))
    $token = [Guid]::NewGuid().ToString('N')
    $menuState = "$runPath/menu-state"
    [IO.Directory]::CreateDirectory($menuState) | Out-Null
    Write-JsonFile "$harnessPlugins/OSFTestHarness.json" @{stateDir=$menuState;artifactsDir=$script:ArtifactRoot;launchToken=$token}
    $gameplayState = $script:StateRoot
    $script:StateRoot = $menuState
    try {
        Set-IniValue "$script:ProfileRoot/StarfieldCustom.ini" 'General' 'bAlwaysActive' '1'
        Set-IniValue "$script:ProfileRoot/Starfield.ini" 'General' 'bAlwaysActive' '1'
        $start = [DateTime]::UtcNow
        $argsList = '-p "{0}" run -e "{1}"' -f $script:Config.TestProfile,$script:Config.Executable
        $script:RunManager = Start-Process -FilePath $moPath -ArgumentList $argsList -WindowStyle Hidden -PassThru
        $session = Wait-Observed 'menu test plugin handshake' { Read-JsonFile "$menuState/session.json" } {param($s) $s -and $s.launchToken -ceq $token} 90
        $games = @(Get-GameProcess)
        if ($games.Count -ne 1) { throw 'Unexpected number of games during startup capture.' }
        $owner = Get-ProcessIdentity $games[0]
        if ($owner.pid -ne $session.pid -or $owner.processStartFileTime -ne $session.processStartFileTime -or $games[0].StartTime.ToUniversalTime() -lt $start.AddSeconds(-1)) {
            throw 'Menu process identity does not match this launch.'
        }
        $owner.profile = $script:Config.TestProfile
        $owner.launchToken = $token
        Write-JsonFile "$menuState/owner.json" $owner
        $null = Wait-Observed 'boot feature installation at main menu' {
            $null = Get-OwnedGame
            if ((Get-Item -LiteralPath $engineLog).LastWriteTimeUtc -ge $start) {
                Select-String -LiteralPath $engineLog -SimpleMatch '[Feature] Input Hook INSTALLED' -Quiet
            }
        } {param($s) $s} 120
        Save-Window startup
        $text = Get-Content -LiteralPath $engineLog -Raw
        $snapshot = $text.IndexOf("[Profile] snapshot 'startup'")
        Assert-Test ($snapshot -gt 0 -and !$text.Contains('[Save] sidecar load')) 'Captured startup at main menu before any load'
        Copy-Item -LiteralPath $engineLog -Destination "$runPath/startup-engine.log"
    } finally {
        if (Test-Path -LiteralPath "$menuState/owner.json") { Stop-TestGame }
        $script:StateRoot = $gameplayState
        Close-RunManager
        [IO.File]::WriteAllLines($listPath,$fullList,[Text.UTF8Encoding]::new($false))
    }
}

function Start-ProfileGameplay {
    Assert-ManagerClosed
    $start = [DateTime]::UtcNow
    try {
        $state = Start-TestGame -RequiredTestMods ($names+$enable)
    } finally {
        # Start-TestGame launches MO2 from this PowerShell process. Authenticate its
        # child before retaining the manager handle used for normal shutdown.
        $owned = @(Get-CimInstance Win32_Process -Filter "Name='ModOrganizer.exe' AND ParentProcessId=$PID" | Where-Object {
            $_.ExecutablePath -eq $moPath -and $_.CreationDate.ToUniversalTime() -ge $start.AddSeconds(-1) -and
            $_.CommandLine.Contains(('-p "{0}" run -e "{1}"' -f $script:Config.TestProfile,$script:Config.Executable))
        })
        if ($owned.Count -eq 1) {
            $manager = Get-Process -Id $owned[0].ProcessId -ErrorAction SilentlyContinue
            if ($manager -and $manager.StartTime.ToUniversalTime().ToString('yyyyMMddHHmmssfff') -ceq $owned[0].CreationDate.ToUniversalTime().ToString('yyyyMMddHHmmssfff')) { $script:RunManager = $manager }
        }
    }
    Write-JsonFile "$runPath/baseline-gameplay.json" $state
    Assert-Test ((Get-Content -LiteralPath $engineLog -Raw).Contains('OSFAnimationProfilingBuild')) 'Verified loaded profiling override'
}

function Invoke-Workload([string]$Name,[scriptblock]$Measure) {
    if ($Name -notin $Workload) { return }
    $script:WindowInProgress = ''
    try {
        if ($Name -ne 'startup' -and $script:NeedsCleanGame) {
            if ($script:Session) { Stop-TestGame }
            Close-RunManager
            Start-ProfileGameplay
            $script:NeedsCleanGame = $false
        }
        & $Measure
    } catch {
        $caseErrors[$Name] = $_.Exception.Message
        Write-Warning "$Name failed: $($caseErrors[$Name])"
        if ($script:WindowInProgress -ceq $Name -and !(Test-Path "$captures/$Name.stats.json")) {
            try { Save-Window $Name } catch { Write-Warning "Partial capture unavailable: $_" }
        }
        foreach ($log in $engineLog,$paperLog) {
            if (Test-Path -LiteralPath $log) {
                try { Copy-Item -LiteralPath $log -Destination (Join-Path $runPath ("$Name-" + [IO.Path]::GetFileName($log))) } catch { Write-Warning "Could not retain $log for $Name." }
            }
        }
        Write-JsonFile "$runPath/workload-errors.json" $caseErrors
        # Another case starts against the known pinned save, even after a half-applied
        # operation, game crash or failed cleanup. An unrelated open game always blocks launch.
        $script:NeedsCleanGame = $true
    }
}

function Get-ReloadProofJson([string]$Original,[string]$Tag,[string]$Node) {
    $pack = $Original | ConvertFrom-Json -AsHashtable
    if ($pack.schema -ne 2 -or $pack.nodes -isnot [array] -or
        @($pack.nodes | Where-Object { $_.id -ieq $Node -or $Tag -in $_['tags'] }).Count) {
        throw 'The private reload fixture must contain a schema-2 node list without this run identity.'
    }
    $pack.nodes += [ordered]@{
        id = $Node; tags = @($Tag); unlisted = $false; placement = 'followActor'
        roles = @(@{name='role0'})
        stages = @(@{loops=0; clips=@('meshes/actors/human/animations/common/cower_idle.af')})
    }
    return $pack | ConvertTo-Json -Depth 50 -Compress
}

function Invoke-CatalogReloadProof {
    $tag = ('catalog-'+$script:Run.id).ToLowerInvariant()
    $node = 'profile.reload.'+$tag
    $fixtureFile = Join-Path $fixtureDir 'workloads.osf.json'
    $baseline = Select-String -LiteralPath $engineLog -Pattern '\[Registry\] (\d+) node\(s\) loaded from (\d+) file\(s\)' | Select-Object -Last 1
    if (!$baseline) { throw 'The active game log has no registry publication with an authored node count.' }
    $nodesBefore = [int]$baseline.Matches[0].Groups[1].Value
    $original = [IO.File]::ReadAllBytes($fixtureFile)
    $replacement = Get-ReloadProofJson ([IO.File]::ReadAllText($fixtureFile)) $tag $node
    $proof = [ordered]@{ passed=$false; tag=$tag; expectedNode=$node; baselineNodes=$nodesBefore; baselineLine=$baseline.Line
        initialSha256=(Get-FileHash -LiteralPath $fixtureFile).Hash }
    try {
        [IO.File]::WriteAllText($fixtureFile,$replacement,[Text.UTF8Encoding]::new($false))
        $proof.editedSha256 = (Get-FileHash -LiteralPath $fixtureFile).Hash
        if ($CatalogTrace) { Start-Window catalog trace } else { Start-Window catalog }
        $null = Invoke-ConsoleCommand ('cgf "OSFProfileSession.ReloadAndMatch" "'+$tag+'"')
        $tagPattern = [regex]::Escape($tag)+'\|'
        $before = Wait-Papyrus ('BEFORE\|'+$tagPattern+'(.*)$')
        $count = Wait-Papyrus ('RELOAD\|'+$tagPattern+'(-?\d+)\s*$')
        $proof.beforeMatch = $before.Groups[1].Value.Trim()
        $proof.returnedNodes = [int]$count.Groups[1].Value
        if ($proof.returnedNodes -gt 0) {
            $match = Wait-Papyrus ('MATCH\|'+$tagPattern+'(.*)$')
            $proof.afterMatch = $match.Groups[1].Value.Trim()
        } else { $proof.afterMatch = '' }
        $proof.passed = !$proof.beforeMatch -and $proof.returnedNodes -eq ($nodesBefore + 1) -and $proof.afterMatch -ceq $node
        if (!$proof.passed) { throw "Reload publication mismatch; expected $($nodesBefore + 1) nodes and $node. See reload-publication.json." }
    } finally {
        [IO.File]::WriteAllBytes($fixtureFile,$original)
        $proof.restoredSha256 = (Get-FileHash -LiteralPath $fixtureFile).Hash
        Write-JsonFile "$runPath/reload-publication.json" $proof
    }
}

if ($LoadFunctionsOnly) { return }

Invoke-Workload startup { Measure-Startup }
Invoke-Workload idle { Start-Window idle; Start-Sleep -Seconds $WindowSeconds; Save-Window idle }
Invoke-Workload cold-import { Invoke-SceneWindow cold-import 2 cold -IncludeStart }
# The authored apparel hide runs against the pinned player before the readied-weapon workload.
Invoke-Workload scene { Invoke-SceneWindow scene 1 scene -IncludeStart }
Invoke-Workload paired { Invoke-SceneWindow paired 2 paired }
Invoke-Workload eight-actors { Invoke-SceneWindow eight-actors 8 eight }
Invoke-Workload first-person { Invoke-SceneWindow first-person 1 first }
Invoke-Workload contact { Invoke-SceneWindow contact 2 contact }
Invoke-Workload camera { Invoke-SceneWindow camera 2 camera }
Invoke-Workload save-load {
    Start-Window save-load
    $saveName = 'OSFProfile' + [DateTime]::UtcNow.ToString('yyyyMMddHHmmss')
    $null = Invoke-ConsoleCommand ('save '+$saveName)
    $save = Wait-Observed 'disposable profiling save' {
        Get-ChildItem -LiteralPath $script:SaveRoot -Filter '*.sfs' | Where-Object Name -Match $saveName | Select-Object -First 1 -ExpandProperty BaseName
    } {param($s) [bool]$s} 30
    $null = Invoke-ConsoleCommand ('load "'+$save+'"')
    $null = Wait-Observed 'disposable save load' { Select-String -LiteralPath $engineLog -SimpleMatch "[Save] sidecar load '$saveName.osf'" -Quiet } {param($s) $s} 45
    $null = Wait-Observed 'resumed gameplay' { Get-GameState } {param($s) $s.loaded -and !$s.snapshotStale} 45
    Start-Sleep -Seconds $WindowSeconds
    Save-Window save-load
}
Invoke-Workload catalog {
    Invoke-CatalogReloadProof
    $hostLog = Join-Path (Split-Path $engineLog) 'OSF UI.log'
    $linesBeforeOpen = @(Get-Content -LiteralPath $hostLog).Count
    $null = Invoke-ConsoleCommand 'cgf "OSF.OpenBrowser"'
    Start-Sleep -Seconds $WindowSeconds
    Save-Window catalog
    $shown = Get-Content -LiteralPath $hostLog | Select-Object -Skip $linesBeforeOpen |
        Select-String -SimpleMatch "prepared menu opened view='osf.animation/browser'" -Quiet
    Assert-Test ([bool]$shown) 'OSF UI displayed the Browser during the measured catalog workload'
}
