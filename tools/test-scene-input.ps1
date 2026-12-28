#requires -Version 7.2
# Test scene controls or a ship bunk in the sibling harness's disposable save and private mod.
[CmdletBinding()]
param([switch]$Interactive, [string]$Harness = (Join-Path $PSScriptRoot '../../OSF Test Harness'),
    [string]$AnimationSettingsCandidate, [switch]$ShipBunk, [string]$ShipObserver)
$ErrorActionPreference = 'Stop'
if (-not $Interactive) { throw '[blocked] This test sends keys to the game and requires explicit -Interactive.' }
if ($ShipBunk -and !$AnimationSettingsCandidate) { throw '[blocked] The bunk test requires private Settings for the regular callback probe.' }
$Scenario = 'AnimationSmoke'
$AnimationProject = Split-Path $PSScriptRoot -Parent
$AnimationHosts = if ($AnimationSettingsCandidate) { 'Isolated' } else { 'Deployed' }
$TranslationRegistration = $false
$Harness = [IO.Path]::GetFullPath($Harness)
. (Join-Path $PSScriptRoot 'SmokeBench.ps1')
foreach ($file in 'scripts/Common','scripts/Environment','scripts/Animation','scripts/Reports','scenarios/AnimationSmoke') {
    . (Join-Path $Harness "$file.ps1")
}
$space = 0x20
$freeWalk = 13; $freeFly = 15 # RE::CameraState

function Invoke-SceneTrial([string]$Action) { Invoke-AnimationCommand 'scene-trial' $Action }
function Wait-SceneTrial([string]$Description, [scriptblock]$Predicate, [int]$Seconds = 10) {
    Wait-Observed $Description { Invoke-SceneTrial 'status' } $Predicate $Seconds
}
function Measure-SpacePress {
    $null = Invoke-SceneTrial 'track-height'
    $before = Invoke-SceneTrial 'status'
    Send-Key $space
    Start-Sleep -Milliseconds 1200
    $after = Invoke-SceneTrial 'status'
    $after.rise = $after.peakHeight - $before.height
    return $after
}

function Test-RegularPress([string]$Name, [switch]$Paused) {
    $before = Invoke-SceneTrial 'status'
    if ($Paused) {
        Send-Key 0x1B
        $null = Wait-Observed 'Pause opened' { Get-GameState } { param($s) 'PauseMenu' -in $s.menus }
    }
    $game = Get-GameState
    if (!$game.foreground -or $game.snapshotStale -or !$game.loaded -or
        ($Paused.IsPresent -ne ('PauseMenu' -in $game.menus))) { throw '[blocked] Unexpected game state before a callback press' }
    Send-Key 0x75 # F6
    Start-Sleep -Milliseconds 250
    if ($Paused) {
        Assert-Test ('PauseMenu' -in (Get-GameState).menus) 'Pause stayed open during F6'
        Send-Key 0x1B
        $null = Wait-Observed 'Pause closed' { Get-GameState } { param($s) 'PauseMenu' -notin $s.menus }
    }
    $after = Invoke-SceneTrial 'status'
    $expected = if ($Paused) { 0 } else { 1 }
    Assert-Test (($after.presses - $before.presses) -eq $expected) "F6 delivered $expected callback(s) during $Name" @{before=$before;after=$after}
    if ($before.inputLocked) {
        Assert-Test ($after.inputLocked -and !$after.movementEnabled -and $after.settled -and $after.camera -eq $before.camera) "Lock and camera remained active during $Name" $after
    }
}

function Test-SceneCallbacks {
    $map = Invoke-SceneTrial 'register'
    Assert-Test ($map.key -eq 0x75) 'Starfield bound the regular callback to F6' $map
    Test-RegularPress 'ordinary gameplay'
    Test-RegularPress 'Pause' -Paused
    foreach ($trial in @(@('thirdperson_hold',20),@('vanity_orbit',1),@('freefly',$freeWalk),@('start',$freeFly))) {
        $null = Invoke-SceneTrial $trial[0]
        $null = Wait-SceneTrial "Scene settled in camera $($trial[1])" {
            param($s) $s.settled -and $s.inputLocked -and !$s.movementEnabled -and $s.camera -eq $trial[1]
        }
        Test-RegularPress "camera $($trial[1])"
        $null = Invoke-SceneTrial 'stop'
        $null = Wait-SceneTrial 'Scene released controls' { param($s) !$s.playing -and !$s.inputLocked -and $s.movementEnabled }
    }
    Test-RegularPress 'restored gameplay'
}

function Test-OnFootInput {
    # Control: the same key must make the player jump, otherwise "no jump" below proves nothing.
    # Gameplay can ignore keys briefly after a load. OSF must never be the reason, so check its lock each time.
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        $free = Measure-SpacePress
        Assert-Test (-not $free.inputLocked) 'OSF holds no input lock outside a scene' $free
    } until ($free.rise -gt 0.1 -or [DateTime]::UtcNow -ge $deadline)
    if ($free.rise -le 0.1) { $null = Save-Capture 'no-jump-outside-scene' }
    Assert-Test ($free.rise -gt 0.1) 'Space jumps outside a scene' $free
    $null = Wait-SceneTrial 'Player landed' { param($s) [Math]::Abs($s.height - ($free.peakHeight - $free.rise)) -lt 0.05 }
    if ($AnimationSettingsCandidate) { Test-SceneCallbacks }

    $baseline = Invoke-SceneTrial 'status'
    Assert-Test $baseline.contextualHotkeys 'Scene hotkeys are connected through OSF Settings' $baseline
    $null = Invoke-SceneTrial 'start'
    $null = Wait-SceneTrial 'Locked orbit scene playing' { param($s) $s.settled -and $s.stage -eq 0 -and !$s.movementEnabled -and $s.camera -eq $freeFly }
    Start-Sleep -Seconds 1 # Clear the Advance cooldown after the start.
    $press = Measure-SpacePress
    $null = Save-Capture 'scene-after-space'
    Assert-Test ($press.stage -eq 1) 'Space advances the locked scene by one stage' $press
    Assert-Test ($press.rise -lt 0.05) 'The same press does not make the player jump' $press
    $null = Invoke-SceneTrial 'stop'
    $ended = Wait-SceneTrial 'Scene released player and camera' { param($s) !$s.playing -and $s.movementEnabled -and $s.camera -eq $baseline.camera }
    Start-Sleep -Milliseconds 500
    $ended = Invoke-SceneTrial 'status'
    Assert-Test ((@($baseline.cameraStack) -join ',') -ceq (@($ended.cameraStack) -join ',')) 'Camera history matches its pre-scene contents' @{before=$baseline;after=$ended}
    Start-Sleep -Seconds 1
    $after = Measure-SpacePress
    Assert-Test ($after.rise -gt 0.1) 'Space jumps again after the scene' $after

    $null = Invoke-SceneTrial 'start-from-dialogue'
    $talking = Wait-SceneTrial 'Orbit scene playing' { param($s) $s.settled -and $s.camera -eq $freeFly }
    # Leaving dialogue pops the player's view, so only the scene's own free-walk entry is left. From the player's
    # view the same scene leaves both.
    Assert-Test ((@($talking.cameraStack) -join ',') -ceq "$freeWalk") 'Orbit took over from the dialogue camera' $talking
    Start-Sleep -Seconds 1 # The engine drops its side of the conversation while the scene owns the camera.
    $null = Invoke-SceneTrial 'stop'
    $null = Wait-SceneTrial 'Player view returned after the scene' { param($s) !$s.playing -and $s.camera -eq $baseline.camera }
    Start-Sleep -Milliseconds 500
    $returned = Invoke-SceneTrial 'status'
    $null = Save-Capture 'dialogue-after-scene'
    Assert-Test ($returned.camera -eq $baseline.camera -and (@($returned.cameraStack) -join ',') -ceq (@($baseline.cameraStack) -join ',')) 'A scene started from the dialogue camera hands back the player view and camera history' @{before=$talking;after=$returned}
}

$lock = $null
$outcome = 'blocked'
$message = 'Scene input acceptance incomplete'
try {
    [IO.Directory]::CreateDirectory((Join-Path $Harness 'state')) | Out-Null
    $lock = [IO.File]::Open((Join-Path $Harness 'state/runner.lock'),'OpenOrCreate','ReadWrite','None')
    if (@(Get-GameProcess).Count) { throw 'An existing game is running' }
    $script:ArtifactRoot = Join-Path $AnimationProject 'build/scene-input'
    $root = Start-RunArtifacts 'SceneInput'
    $AnimationStagedModRoot = Join-Path $root 'mods/OSF Animation'
    $AnimationSourceHash = (Get-SmokeSourceIdentity $AnimationProject).sha256
    Build-PrivateSmokeEngine $AnimationProject $AnimationStagedModRoot
    if ((Get-SmokeSourceIdentity $AnimationProject).sha256 -ne $AnimationSourceHash) { throw 'Source changed during build' }
    $fixtures = Join-Path $root 'fixtures'
    & (Join-Path $PSScriptRoot 'BuildSmokeFixtures.ps1') -OutputRoot $fixtures
    Copy-Tree (Join-Path $AnimationProject 'test/smoke/Data') $AnimationStagedModRoot
    Copy-Tree $fixtures $AnimationStagedModRoot
    if ($ShipBunk) {
        . (Join-Path $PSScriptRoot 'ShipCameraTrial.ps1')
        Copy-Item -LiteralPath $ShipObserver -Destination "$AnimationStagedModRoot/SFSE/Plugins/ShipObserver.dll"
    }
    if ($AnimationSettingsCandidate) {
        Write-JsonFile (Join-Path $AnimationStagedModRoot 'SFSE/Plugins/OSF/Settings/schemas/osf.inputtrial.json') @{
            groups=@{};hotkeys=@{regular=@{label='Regular callback';default='F6'}}
        }
    }
    Initialize-AnimationHarness
    $null = Start-TestGame -RefocusAfterLoad
    $identity = Get-ProcessIdentity (Get-OwnedGame)
    $script:AnimationSession = Wait-Observed 'Animation private handshake' {
        Read-JsonFile (Join-Path $script:AnimationMailbox 'session.json')
    } { param($s) Test-AnimationSession $s $identity $script:AnimationLaunchToken } 15
    $modules = @((Get-OwnedGame).Modules | Where-Object { $_.ModuleName -in @($script:Run.animationExpectedModules.name) -or $_.ModuleName -match '^OSF' } | ForEach-Object {
        @{name=$_.ModuleName;path=$_.FileName;sha256=(Get-FileHash -LiteralPath $_.FileName).Hash}
    })
    Write-JsonFile (Join-Path $root 'loaded-modules.json') $modules
    Assert-AnimationLoadedModules $modules $script:Run.animationExpectedModules

    if ($ShipBunk) {
        Invoke-ShipCameraTrial
        $message = 'Ship camera checks complete. Inspect cabin captures for lighting.'
    } else {
        Test-OnFootInput
        $message = 'Space, jump suppression and dialogue-camera handback passed.'
        if ($AnimationSettingsCandidate) { $message += ' Regular hotkeys passed in all four locked cameras and stayed silent in Pause.' }
    }
    $outcome = 'passed'
} catch {
    $message = $_.Exception.Message
    if ($message.StartsWith('[failed]')) { $outcome = 'failed' }
    Write-Warning $_.ScriptStackTrace
    Write-Warning $message
} finally {
    try {
        if ($script:Session) {
            try { Stop-TestGame } catch { $message += " Cleanup failed. $_"; $outcome = 'blocked' }
        }
        if ($script:Run) { Finish-RunArtifacts $outcome $message }
    } finally { if ($lock) { $lock.Dispose() } }
}
if ($outcome -eq 'blocked') { exit 2 }
if ($outcome -eq 'failed') { exit 1 }
exit 0
