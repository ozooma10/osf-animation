# The disposable fixture starts on foot. Reuse the boarding bench's generated home ship lookup.
$ships = Join-Path $AnimationProject '../OSF Seamless Spaceships'
if (!$ShipObserver) { $ShipObserver = Join-Path $ships 'build/windows/x64/releasedbg/ShipObserver.dll' }
$Route = 'Dock'
. (Join-Path $ships 'tools/profiling/ShipRoute.ps1')

function Get-BunkView([string]$Name) {
    Start-Sleep -Milliseconds 900
    $view = Invoke-SceneTrial 'ship'
    $status = Invoke-SceneTrial 'status'
    Add-Evidence 'bunk' $Name @{view=$view;scene=$status;position=(Get-GameState).position}
    $null = Save-Capture $Name
    Write-Host "$Name camera=$($status.camera) space=$($view.space) pilot=$($view.pilot) collision=$($view.collision) zoom=$($view['zoom'])"
    $view
}

function Enter-TestShip {
    Start-Sleep -Seconds 5
    $start = (Get-GameState).cellFormId
    Send-ShipCommand 'player.moveto 00023604'
    $null = Wait-ShipCell $start -Outside
    Start-Sleep -Seconds 5
    Send-ShipCommand 'player.addperk 00010D73'
    Send-ShipCommand 'startquest 002C0FD8'
    Start-Sleep -Seconds 1
    Send-ShipCommand 'cqf 002C0FD8 SetHomeShip 00055FC0'
    Start-Sleep -Seconds 12
    $map = [IO.MemoryMappedFiles.MemoryMappedFile]::OpenExisting("Local\ShipObserver-$((Get-OwnedGame).Id)")
    try {
        $maps = @{ShipObserver=$map.CreateViewAccessor()}
        try { $ship = Get-ShipBay } finally { $maps.ShipObserver.Dispose() }
    } finally { $map.Dispose() }
    Send-ShipCommand "player.moveto $($ship.id)"
    $null = Wait-ShipCell $ship.cell
    Start-Sleep -Seconds 7
    $seat = Get-BunkView 'pilot'
    if (!$seat.pilot -or $seat.space) { throw '[blocked] Expected the pilot seat on the landing pad' }
    Send-Key 0x20 1000 # Hold Space to take off
    Start-Sleep -Seconds 24
    $null = Wait-Observed 'Pilot in orbit after takeoff' {
        $state = Get-GameState
        if ($state.loaded -and !$state.snapshotStale) { Invoke-SceneTrial 'ship' }
    } { param($v) $v -and $v.space -and $v.pilot } 50
    Start-Sleep -Seconds 5
    $null = Get-BunkView 'in-orbit'
    Send-Key 0x45 1000 # Hold E to leave the pilot seat
    Start-Sleep -Seconds 8
    $cabin = Get-BunkView 'aboard'
    if ($cabin.ship -ne [Convert]::ToUInt32($ship.id,16) -or !$cabin.space -or $cabin.pilot) {
        throw '[blocked] Player did not leave the pilot seat inside the generated ship in orbit'
    }
}

function Start-BunkScene($Bed) {
    $null = Invoke-SceneTrial "bunk-$($Bed.id)"
    $null = Wait-SceneTrial 'Bunk scene locked in third person' {
        param($s) $s.settled -and $s.inputLocked -and !$s.movementEnabled -and $s.camera -eq 20
    }
}

function Switch-BunkCamera([int]$Camera) {
    $null = Invoke-Input 'click' @('--at-cursor','--button','middle')
    $null = Wait-SceneTrial "Middle mouse selected camera $Camera" {
        param($s) $s.camera -eq $Camera -and $s.inputLocked -and !$s.movementEnabled
    }
}

function Stop-BunkScene([string]$Name) {
    Send-Key 0x23 # End
    $null = Wait-SceneTrial 'End released controls and returned to third person' {
        param($s) !$s.inputLocked -and $s.movementEnabled -and !$s.playing -and $s.camera -eq 20
    }
    $restored = Get-BunkView $Name
    Assert-Test ($restored.collision -and $restored.space -and !$restored.pilot) "Collision restored after $Name" $restored
}

function Test-BunkActivation($Bed, [double]$TurnRadians) {
    # Calibrate from the earlier mouse turn. Approach the mattress from the player's
    # shoulder and check the engine's actual target after each movement.
    $scale = 155 / $TurnRadians
    $view = Invoke-SceneTrial 'ship'
    foreach ($offset in 0,-0.45,0.45,[Math]::PI) {
        foreach ($down in 0.85,0.5,1.15) {
            if ($view.crosshair -eq $Bed.id) { break }
            if ($view.forward.Count -ne 3 -or !$view.collision -or $null -eq $view.zoom) {
                throw '[blocked] Cannot aim without the restored third-person view'
            }
            $f = $view.forward
            $yaw = $Bed.yaw + $offset - [Math]::Atan2($f[0], $f[1])
            $dx = [int]($scale * [Math]::IEEERemainder($yaw, 2 * [Math]::PI))
            $dy = [int]($scale * ($down + [Math]::Asin($f[2])))
            $null = Invoke-Input 'move' @('--dx',[string]$dx,'--dy',[string]$dy)
            Start-Sleep -Milliseconds 600
            $view = Invoke-SceneTrial 'ship'
            Add-Evidence 'aim' 'bunk' $view
        }
        if ($view.crosshair -eq $Bed.id) { break }
    }
    $null = Save-Capture 'bed-target'
    $target = Invoke-SceneTrial 'ship'
    if ($target.crosshair -ne $Bed.id) { throw '[blocked] Could not target the original bunk in third person' }
    Assert-Test ($target.collision -and !$target.sleep) 'Reticle on the original bunk with collision restored' $target
    Send-Key 0x45 # E, normal Activate
    Start-Sleep -Seconds 2
    $null = Save-Capture 'bed-activation'
    $menu = Invoke-SceneTrial 'ship'
    Assert-Test ($menu.sleep -eq $true) 'E opened SleepWaitMenu at the same bunk after both scenes' $menu
}

function Invoke-ShipCameraTrial {
    $binding = Invoke-SceneTrial 'register'
    Assert-Test ($binding.key -eq 0x75) 'Starfield bound the regular callback to F6' $binding
    Enter-TestShip
    $bunks = (Invoke-SceneTrial 'bunks').bunks
    Add-Evidence 'ship' 'bunks' $bunks
    $bed = $bunks | Select-Object -First 1
    if (!$bed) { throw '[blocked] No AnimFurnBed furniture in the current ship' }
    $id = '{0:X8}' -f $bed.id
    Send-ShipCommand "player.moveto $id"
    Start-Sleep -Seconds 2
    Send-ShipCommand 'cgf "Game.ForceThirdPerson"'
    $null = Wait-SceneTrial 'Third person by the bunk' { param($s) $s.camera -eq 20 -and $s.movementEnabled }
    $before = Get-BunkView 'before'
    if (!$before.space -or $before.pilot -or !$before.collision) { throw '[blocked] Need native collision on before the orbital bunk test' }
    Test-RegularPress 'on foot in the cabin'
    Start-BunkScene $bed
    $locked = Get-BunkView 'locked'
    Assert-Test ($locked.space -and !$locked.collision) 'Skipped orbit disabled third-person collision in space' $locked
    Test-RegularPress 'locked third person by the bunk'
    $null = Invoke-Input 'move' @('--dx','155','--dy','0')
    $turn = Get-BunkView 'turned'
    $null = Invoke-Input 'wheel' @('--dy','-360')
    $zoom = Get-BunkView 'zoomed'
    if ($null -ne $turn.zoom -and $null -ne $zoom.zoom -and [Math]::Abs($turn.zoom-$zoom.zoom) -le 0.01) {
        $null = Invoke-Input 'wheel' @('--dy','120')
        $zoom = Get-BunkView 'zoomed-in'
    }
    if ($locked.forward.Count -ne 3 -or $turn.forward.Count -ne 3 -or $null -eq $zoom.zoom -or $null -eq $turn.zoom) {
        throw '[blocked] Missing native third-person ray or zoom samples'
    }
    $dot = 0.0
    foreach ($i in 0..2) { $dot += $locked.forward[$i]*$turn.forward[$i] }
    Add-Evidence 'motion' 'third person' @{dot=$dot;before=$turn.zoom;after=$zoom.zoom}
    Assert-Test ($dot -lt 0.9999) 'Mouse movement turned the third-person view' $dot
    Assert-Test ([Math]::Abs($turn.zoom-$zoom.zoom) -gt 0.01) 'Mouse wheel changed third-person zoom' $zoom
    Switch-BunkCamera $freeWalk
    $null = Get-BunkView 'free-camera'
    Test-RegularPress 'OSF free camera in the cabin'
    Start-Sleep -Seconds 2
    $null = Get-BunkView 'free-camera-settled'
    Switch-BunkCamera 20
    $back = Get-BunkView 'back-in-third'
    Assert-Test (!$back.collision) 'Collision stayed off when returning to third person' $back
    Stop-BunkScene 'third-person-exit'
    Test-RegularPress 'restored gameplay'
    Start-BunkScene $bed
    Switch-BunkCamera $freeWalk
    $null = Get-BunkView 'second-free-camera'
    Stop-BunkScene 'free-camera-exit'

    Test-BunkActivation $bed ([Math]::Acos($dot))
}
