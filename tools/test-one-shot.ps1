#requires -Version 7.2
# Background-only acceptance using the sibling harness's disposable save and private mod.
[CmdletBinding()]
param([string]$Harness = (Join-Path $PSScriptRoot '../../OSF Test Harness'))
$ErrorActionPreference = 'Stop'
$Scenario = 'AnimationSmoke'
$AnimationProject = Split-Path $PSScriptRoot -Parent
$AnimationHosts = 'Deployed'
$TranslationRegistration = $false
$Harness = [IO.Path]::GetFullPath($Harness)
. (Join-Path $PSScriptRoot 'SmokeBench.ps1')
foreach ($file in 'scripts/Common','scripts/Environment','scripts/Animation','scripts/Reports','scenarios/AnimationSmoke') {
    . (Join-Path $Harness "$file.ps1")
}

function Build-OneShotEngine([string]$Destination) {
    $oldMods = $env:XSE_SF_MODS_PATH
    $oldGame = $env:XSE_SF_GAME_PATH
    Push-Location $AnimationProject
    try {
        $env:XSE_SF_MODS_PATH = Split-Path $Destination -Parent
        $env:XSE_SF_GAME_PATH = $null
        [IO.Directory]::CreateDirectory($env:XSE_SF_MODS_PATH) | Out-Null
        xmake f -y -p windows -a x64 -m releasedbg -o build/smoke-native --animation_smoke=y --profiling=n
        if ($LASTEXITCODE) { throw 'Private configuration failed' }
        xmake build -y -j6 'OSF Animation'
        if ($LASTEXITCODE) { throw 'Private build failed' }
        xmake install -y -o $Destination 'OSF Animation'
        if ($LASTEXITCODE) { throw 'Private staging failed' }
        $dll = 'OSF Animation.dll'
        if ((Get-FileHash "build/smoke-native/windows/x64/releasedbg/$dll").Hash -ne
            (Get-FileHash (Join-Path $Destination "SFSE/Plugins/$dll")).Hash) { throw 'Private DLL mismatch' }
    } finally {
        $env:XSE_SF_MODS_PATH = $oldMods
        $env:XSE_SF_GAME_PATH = $oldGame
        xmake f -y -p windows -a x64 -m releasedbg -o build --animation_smoke=n --profiling=n
        Pop-Location
        if ($LASTEXITCODE) { throw 'Production configuration restore failed' }
    }
}

function Write-OneShotWave([string]$Path, [int]$Frames, [int]$Period = 60, [switch]$Wem) {
    # 24 kHz mono PCM, low level. Replacing a file changes its frequency and decoded byte count.
    $wave = [byte[]]::new(2 * $Frames)
    for ($i = 0; $i -lt $Period; $i++) {
        $sample = [int16](90 * [Math]::Sin(2 * [Math]::PI * $i / $Period))
        [BitConverter]::GetBytes($sample).CopyTo($wave, 2 * $i)
    }
    for ($n = 2 * $Period; $n -lt $wave.Length; $n *= 2) {
        [Array]::Copy($wave, 0, $wave, $n, [Math]::Min($n, $wave.Length - $n))
    }
    $w = [IO.BinaryWriter]::new([IO.File]::Create($Path))
    try {
        $w.Write([Text.Encoding]::ASCII.GetBytes('RIFF')); $w.Write([int](36 + $wave.Length + 20 * [int]$Wem.IsPresent))
        $w.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt '))
        if ($Wem) { $w.Write([int]24); $w.Write([uint16]0xfffe) } else { $w.Write([int]16); $w.Write([int16]1) }
        $w.Write([int16]1); $w.Write([int]24000); $w.Write([int]48000)
        $w.Write([int16]2); $w.Write([int16]16)
        if ($Wem) {
            # 16-byte aligned Wwise PCM data, mono standard channel mask (Audio/PcmWem.h).
            $w.Write([int16]6); $w.Write([int16]0); $w.Write([int]0x4101)
            $w.Write([Text.Encoding]::ASCII.GetBytes('JUNK')); $w.Write([int]4); $w.Write([int]0)
        }
        $w.Write([Text.Encoding]::ASCII.GetBytes('data'))
        $w.Write([int]$wave.Length); $w.Write($wave)
    } finally { $w.Dispose() }
}

function Wait-OneShot([long]$Posted, [int]$Live, [int]$Seconds = 6) {
    Wait-Observed "$Posted Wwise posts with $Live retained" { Invoke-AnimationCommand 'one-shot' 'status' } {
        param($s) $s.posted -eq $Posted -and $s.reaped -eq ($Posted - $Live) -and $s.live -eq $Live -and
            ($Live -or ($s.bytes -eq 0 -and $s.playing -eq 0))
    } $Seconds
}

function Test-VoiceAPI {
    $cancel = Invoke-AnimationCommand 'voice' 'cancel'
    Assert-Test ($cancel.version -eq 0x10001 -and $cancel.handle -gt 0 -and $cancel.state -eq -2) 'Services 1.1 cancelled before posting' $cancel
    $start = Invoke-AnimationCommand 'voice' 'play'
    Assert-Test ($start.handle -gt 0 -and $start.state -eq 1 -and $start.seconds -eq -1) 'Native voice starts pending' $start
    $first = Wait-Observed 'Native voice playing' { Invoke-AnimationCommand 'voice' 'status' } { param($s) $s.state -eq 2 }
    Assert-Test ($first.seconds -eq 20) 'Decoded WAV duration available' $first
    $null = Invoke-AnimationCommand 'voice' 'play'
    $second = Wait-Observed 'Standalone voice replaced' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.state -eq 2 -and $s.previous -eq 3
    }
    Assert-Test ($second.handle -ne $first.handle -and $second.seconds -eq 20) 'Replacement uses a fresh handle' $second
    $null = Invoke-AnimationCommand 'voice' 'missing'
    $failed = Wait-Observed 'Unreadable line failed' { Invoke-AnimationCommand 'voice' 'status' } { param($s) $s.state -eq -1 }
    Assert-Test ($failed.previous -eq 2) 'Failed replacement preserves current speech' $failed
    $null = Invoke-AnimationCommand 'voice' 'stop'
    $null = Wait-Observed 'Native stop completed' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.previous -eq 3 -and !$s.bytes
    }
    foreach ($format in 'mp3','wem') {
        $null = Invoke-AnimationCommand 'voice' $format
        $ended = Wait-Observed "Native $format completed" { Invoke-AnimationCommand 'voice' 'status' } {
            param($s) $s.state -eq 3 -and !$s.bytes
        }
        $expected = if ($format -eq 'mp3') { 0.5 } else { 1.0 }
        Assert-Test ([Math]::Abs($ended.seconds - $expected) -lt 0.1) "Native $format duration retained after completion" $ended
    }
    $null = Invoke-AnimationCommand 'voice' 'papyrus'
    $response = Wait-Observed 'Papyrus reported voice test' { Invoke-AnimationCommand 'voice' 'status' } { param($s) $null -ne $s.script }
    $p = $response.script
    Assert-Test ($p.handle -gt 0 -and $p.refused -and $p.observed -eq 2 -and $p.seconds -eq 20 -and $p.stopped -and
        $p.ended -eq 3 -and $p.nativeState -eq $p.ended -and $p.nativeDuration -eq $p.seconds) 'Papyrus and C++ agree on the same voice' $response
    Assert-Test ($response.posted -eq ($cancel.posted + 5) -and $response.reaped -eq $response.posted -and
        !$response.bytes -and $response.cachedBytes -eq $cancel.cachedBytes) 'Public API released every posted clip' $response
    $script:Run.voiceAPI = $response
}

$lock = $null
$outcome = 'blocked'
$message = 'One-shot acceptance incomplete'
try {
    [IO.Directory]::CreateDirectory((Join-Path $Harness 'state')) | Out-Null
    $lock = [IO.File]::Open((Join-Path $Harness 'state/runner.lock'),'OpenOrCreate','ReadWrite','None')
    if (@(Get-GameProcess).Count) { throw 'An existing game is running' }
    $script:ArtifactRoot = Join-Path $AnimationProject 'build/one-shot'
    $root = Start-RunArtifacts 'OneShot'
    Copy-Item -LiteralPath $PSCommandPath -Destination (Join-Path $root 'scenario-source')
    $AnimationStagedModRoot = Join-Path $root 'mods/OSF Animation'
    $AnimationSourceHash = (Get-SmokeSourceIdentity $AnimationProject).sha256
    Build-OneShotEngine $AnimationStagedModRoot
    if ((Get-SmokeSourceIdentity $AnimationProject).sha256 -ne $AnimationSourceHash) { throw 'Source changed during build' }
    $fixtures = Join-Path $root 'fixtures'
    & (Join-Path $PSScriptRoot 'BuildSmokeFixtures.ps1') -OutputRoot $fixtures
    Copy-Item -LiteralPath (Join-Path $fixtures 'Scripts/OSFAnimationSmoke.pex') -Destination (Join-Path $AnimationStagedModRoot 'Scripts')
    $sounds = Join-Path $AnimationStagedModRoot 'OSF/OneShot'
    [IO.Directory]::CreateDirectory($sounds) | Out-Null
    Write-OneShotWave (Join-Path $sounds 'play.wav') 480000
    Write-OneShotWave (Join-Path $sounds 'voice.wem') 24000 -Wem
    & ffmpeg -nostdin -v error -i (Join-Path $sounds 'play.wav') -t 0.5 -codec:a libmp3lame (Join-Path $root 'new.mp3')
    if ($LASTEXITCODE) { throw 'MP3 generation failed' }
    [IO.File]::WriteAllBytes((Join-Path $sounds 'slot.mp3'), [byte[]]::new(1))
    for ($i = 0; $i -lt 256; $i++) { Write-OneShotWave (Join-Path $sounds "$i.wav") (1600 + $i) }
    Initialize-AnimationHarness
    $null = Start-TestGame
    $identity = Get-ProcessIdentity (Get-OwnedGame)
    $script:AnimationSession = Wait-Observed 'Animation private handshake' {
        Read-JsonFile (Join-Path $script:AnimationMailbox 'session.json')
    } { param($s) Test-AnimationSession $s $identity $script:AnimationLaunchToken } 15
    $modules = @((Get-OwnedGame).Modules | Where-Object {
        $_.ModuleName -in @($script:Run.animationExpectedModules.name) -or $_.ModuleName -match '^OSF'
    } | ForEach-Object { @{name=$_.ModuleName;path=$_.FileName;sha256=(Get-FileHash -LiteralPath $_.FileName).Hash} })
    Write-JsonFile (Join-Path $root 'loaded-modules.json') $modules
    Assert-AnimationLoadedModules $modules $script:Run.animationExpectedModules
    $script:Run.animationLoadedModulesVerified = $true

    $privateSounds = Join-Path $script:ModRoot 'OSF Animation Testing - Animation/OSF/OneShot'
    $baseline = Wait-OneShot 0 0
    $null = Invoke-AnimationCommand 'one-shot' 'play'
    $first = Wait-OneShot 1 1
    Assert-Test ($first.playing -and $first.bytes -eq 960064) 'First WAV posted on the player emitter' $first
    Write-OneShotWave (Join-Path $privateSounds 'play.wav') 720000 40
    $null = Invoke-AnimationCommand 'one-shot' 'play'
    $second = Wait-OneShot 2 1
    Assert-Test ($second.playing -and $second.playing -ne $first.playing -and $second.bytes -eq 1440064) 'Replaced file read fresh and original released' $second
    $null = Invoke-AnimationCommand 'one-shot' 'close'
    $closed = Wait-OneShot 2 0
    Assert-Test ($closed.bytes -eq 0) 'Explicit close received end callback' $closed
    for ($i = 8; $i -le 256; $i += 8) {
        $null = Invoke-AnimationCommand 'one-shot' 'batch'
        $batch = Wait-OneShot (2 + $i) 0
    }
    Assert-Test ($batch.batchFiles -eq 256 -and $batch.cachedBytes -eq $baseline.cachedBytes) '256 distinct files ended with no retained media or cache growth' $batch

    $save = @(Get-ChildItem -LiteralPath $script:SaveRoot -Filter '*.sfs' -File)
    if ($save.Count -ne 1 -or $save[0].BaseName -notmatch '^[A-Za-z0-9_-]+$') { throw 'Expected one private fixture save' }
    $null = Invoke-AnimationCommand 'one-shot' 'play'
    $before = Wait-OneShot 259 1
    $null = Invoke-ConsoleCommand ('load "' + $save[0].BaseName + '"')
    $after = Wait-Observed 'Save load while playing' { Invoke-AnimationCommand 'one-shot' 'status' } {
        param($s) $s.resets -gt $before.resets -and $s.reaped -eq 259 -and !$s.live -and !$s.bytes
    } 45
    $null = Wait-Observed 'Loaded gameplay' { Get-GameState } { param($s) $s.loaded -and !$s.snapshotStale } 30
    Assert-Test (!$after.playing) 'World replacement stopped and released the active voice' $after
    Write-OneShotWave (Join-Path $privateSounds 'play.wav') 6000
    $null = Invoke-AnimationCommand 'one-shot' 'play'
    $restored = Wait-OneShot 260 0
    Assert-Test ($restored.reaped -eq 260) 'Fresh voice after load completed naturally' $restored
    Write-OneShotWave (Join-Path $privateSounds 'play.wav') 480000
    $null = Invoke-AnimationCommand 'one-shot' 'spawn'
    $null = Wait-Observed 'Disposable actor loaded' { Invoke-AnimationCommand 'one-shot' 'status' } { param($s) $s.peerLoaded }
    $null = Invoke-AnimationCommand 'one-shot' 'peer'
    $speaker = Wait-OneShot 261 1
    Assert-Test ($speaker.playing -and $speaker.emitters -gt $restored.emitters) 'Separate emitter playing on temporary actor' $speaker
    $null = Invoke-AnimationCommand 'one-shot' 'retire'
    $retired = Wait-Observed 'Actor disabled and deleted' { Invoke-AnimationCommand 'one-shot' 'status' } {
        param($s) $s.retired -and $s.emitters -eq $restored.emitters -and !$s.live -and !$s.playing
    } 10
    Assert-Test (!$retired.bytes -and $retired.reaped -eq 261) 'Actor unload released the playing clip' $retired

    # Same bytes, differing only in whether the filename was mapped at launch.
    $slot = Join-Path $privateSounds 'slot.mp3'
    $latePath = Join-Path $privateSounds 'late.mp3'
    Copy-Item -LiteralPath (Join-Path $root 'new.mp3') -Destination "$slot.tmp"
    [IO.File]::Move("$slot.tmp", $slot, $true)
    Copy-Item -LiteralPath $slot -Destination $latePath
    Assert-Test ((Get-FileHash $slot).Hash -eq (Get-FileHash $latePath).Hash) 'MP3 control files match'
    $null = Invoke-AnimationCommand 'one-shot' 'slot'
    $mapped = Wait-OneShot 262 0
    Assert-Test ($mapped.cachedBytes -eq $baseline.cachedBytes) 'MP3 atomically replaced at a pre-mapped path completed' $mapped
    $log = Join-Path $script:Run.logs 'OSF Animation.log'
    $offset = (Get-Item -LiteralPath $log).Length
    $null = Invoke-AnimationCommand 'one-shot' 'late'
    $late = Wait-Observed 'Late MP3 post or file preparation failure' {
        $s = Invoke-AnimationCommand 'one-shot' 'status'
        $s.failed = (Get-Item -LiteralPath $log).Length -gt $offset -and
            [bool](Select-String -LiteralPath $log -SimpleMatch "Temporary media preparation failed 'OSF/OneShot/late.mp3'" -Quiet)
        $s
    } { param($s) $s.failed -or $s.posted -eq 263 }
    $script:Run.lateFilePosted = $late.posted -eq 263
    if ($script:Run.lateFilePosted) { $null = Wait-OneShot 263 0 }
    $null = Invoke-AnimationCommand 'one-shot' 'close'
    Test-VoiceAPI
    $message = "One-shot lifecycle and public voice APIs passed. MO2 file created after launch posted = $($script:Run.lateFilePosted)."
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
