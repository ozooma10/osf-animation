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
        param($s) $s.state -eq 2 -and $s.previous -eq 4
    }
    Assert-Test ($second.handle -ne $first.handle -and $second.seconds -eq 20) 'Replacement uses a fresh handle' $second
    $stale = Invoke-AnimationCommand 'voice' 'stop-stale'
    Assert-Test ($stale.handle -eq $second.handle -and $stale.state -eq 2) 'Stale handle cannot stop replacement' $stale
    $kept = Invoke-AnimationCommand 'voice' 'cancel-incoming'
    Assert-Test ($kept.handle -eq $second.handle -and $kept.state -eq 2) 'Cancelling pending line preserves current speech' $kept
    $null = Invoke-AnimationCommand 'voice' 'stop-outgoing'
    $next = Wait-Observed 'Pending line survived targeted stop' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.state -eq 2 -and $s.previous -eq 4
    }
    Assert-Test ($next.handle -ne $kept.handle -and $next.seconds -eq 20) 'Stopping current speech preserves incoming line' $next
    $null = Invoke-AnimationCommand 'voice' 'missing'
    $failed = Wait-Observed 'Unreadable line failed' { Invoke-AnimationCommand 'voice' 'status' } { param($s) $s.state -eq -1 }
    Assert-Test ($failed.previous -eq 2) 'Failed replacement preserves current speech' $failed
    $null = Invoke-AnimationCommand 'voice' 'stop'
    $null = Wait-Observed 'Native stop completed' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.previous -eq 4 -and !$s.bytes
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
        $p.ended -eq 4 -and $p.nativeState -eq $p.ended -and $p.nativeDuration -eq $p.seconds) 'Papyrus and C++ agree on targeted interruption' $response
    Assert-Test ($response.posted -eq ($cancel.posted + 6) -and $response.reaped -eq $response.posted -and
        !$response.bytes -and $response.cachedBytes -eq $cancel.cachedBytes) 'Public API released every posted clip' $response
    $script:Run.voiceAPI = $response
}

function New-VoiceBytes([string]$Format) {
    # Generate a new quiet tone to stdout. No file, plugin or Data folder holds these clips.
    $encoder = [Diagnostics.ProcessStartInfo]::new((Get-Command ffmpeg -CommandType Application | Select-Object -First 1).Source)
    $encoder.UseShellExecute = $false
    $encoder.CreateNoWindow = $true
    $encoder.RedirectStandardOutput = $true
    $encoder.Arguments = "-nostdin -v error -f lavfi -i sine=frequency=330:sample_rate=24000:duration=1 -af volume=0.02 -f $Format pipe:1"
    $stream = [IO.MemoryStream]::new()
    $process = [Diagnostics.Process]::Start($encoder)
    try {
        $process.StandardOutput.BaseStream.CopyTo($stream)
        $process.WaitForExit()
        if ($process.ExitCode -or !$stream.Length) { throw "No $Format memory fixture" }
        return ,$stream.ToArray()
    } finally { $process.Dispose(); $stream.Dispose() }
}

function Test-MemoryVoice {
    $cancel = Invoke-AnimationCommand 'voice' 'cancel-buffer'
    Assert-Test ($cancel.handle -gt 0 -and $cancel.state -eq -2 -and $cancel.inputBytes -eq 0) 'Cancelled buffer released before posting' $cancel
    $null = Invoke-AnimationCommand 'voice' 'play'
    $null = Wait-Observed 'File before PCM' { Invoke-AnimationCommand 'voice' 'status' } { param($s) $s.state -eq 2 }
    $request = Invoke-AnimationCommand 'voice' 'pcm'
    Assert-Test ($request.state -eq 1 -and $request.inputBytes -eq 480000) 'PCM copied before caller released it' $request
    $playing = Wait-Observed 'PCM replaced file' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.state -eq 2 -and $s.previous -eq 4 -and $s.bytes -eq 480064 -and !$s.inputBytes
    }
    Assert-Test ($playing.seconds -eq 10) 'Native PCM duration and ownership' $playing
    $null = Invoke-AnimationCommand 'voice' 'bad-buffer'
    $failed = Wait-Observed 'Malformed memory input failed' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.state -eq -1 -and !$s.inputBytes
    }
    Assert-Test ($failed.previous -eq 2) 'Malformed replacement preserved PCM' $failed
    $null = Invoke-AnimationCommand 'voice' 'stop-previous'
    $null = Wait-Observed 'PCM stopped' { Invoke-AnimationCommand 'voice' 'status' } {
        param($s) $s.previous -eq 4 -and !$s.bytes
    }

    $results = [ordered]@{native=$playing}
    foreach ($format in 'wav','mp3','flac','s16le') {
        $bytes = New-VoiceBytes $format
        $token = [guid]::NewGuid().ToString('N')
        $mapping = [IO.MemoryMappedFiles.MemoryMappedFile]::CreateNew("Local\OSFVoice_$token", $bytes.Length)
        try {
            $view = $mapping.CreateViewStream()
            try { $view.Write($bytes, 0, $bytes.Length) } finally { $view.Dispose() }
            $mode = if ($format -eq 's16le') { 'raw' } else { 'shared' }
            $null = Invoke-AnimationCommand 'voice' ("{0}:{1}:{2}" -f $mode,$bytes.Length,$token)
            $ack = Wait-Observed "Papyrus copied $format" { Invoke-AnimationCommand 'voice' 'status' } {
                param($s) $null -ne $s.script
            }
        } finally { $mapping.Dispose() }
        Assert-Test ($ack.script.handle -gt 0 -and $ack.script.refused) "Papyrus accepted $format from shared memory and rejected invalid sizes" $ack
        $ended = Wait-Observed "$format finished after producer closed" { Invoke-AnimationCommand 'voice' 'status' } {
            param($s) $s.script.nativeState -in @(-2,-1,3,4) -and !$s.bytes -and !$s.inputBytes
        }
        Assert-Test ($ended.script.nativeState -eq 3 -and [Math]::Abs($ended.script.nativeDuration - 1) -lt 0.12) "Shared $format completed with expected duration" $ended
        $results[$format] = $ended
    }
    Assert-Test ($ended.posted -eq ($cancel.posted + 6) -and $ended.reaped -eq $ended.posted -and
        $ended.inputBytes -eq 0 -and $ended.bytes -eq 0 -and $ended.cachedBytes -eq $cancel.cachedBytes) 'All memory inputs and posts released without cache growth' $ended
    $script:Run.memoryVoice = $results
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
    $null = Invoke-AnimationCommand 'one-shot' 'load'
    $before = Wait-OneShot 260 2
    Assert-Test ($before.voiceState -eq 2) 'Standalone voice posted before save load' $before
    $null = Invoke-ConsoleCommand ('load "' + $save[0].BaseName + '"')
    $after = Wait-Observed 'Save load while playing' { Invoke-AnimationCommand 'one-shot' 'status' } {
        param($s) $s.resets -gt $before.resets -and $s.reaped -eq 260 -and !$s.live -and !$s.bytes
    } 45
    $null = Wait-Observed 'Loaded gameplay' { Get-GameState } { param($s) $s.loaded -and !$s.snapshotStale } 30
    Assert-Test (!$after.playing -and $after.voiceState -eq 4) 'World replacement interrupted speech and released both clips' $after
    Write-OneShotWave (Join-Path $privateSounds 'play.wav') 6000
    $null = Invoke-AnimationCommand 'one-shot' 'play'
    $restored = Wait-OneShot 261 0
    Assert-Test ($restored.reaped -eq 261) 'Fresh voice after load completed naturally' $restored
    Write-OneShotWave (Join-Path $privateSounds 'play.wav') 480000
    $null = Invoke-AnimationCommand 'one-shot' 'spawn'
    $null = Wait-Observed 'Disposable actor loaded' { Invoke-AnimationCommand 'one-shot' 'status' } { param($s) $s.peerLoaded }
    $null = Invoke-AnimationCommand 'one-shot' 'peer'
    $speaker = Wait-OneShot 263 2
    Assert-Test ($speaker.playing -and $speaker.voiceState -eq 2 -and $speaker.emitters -gt $restored.emitters) 'Separate emitter playing on temporary actor' $speaker
    $null = Invoke-AnimationCommand 'one-shot' 'retire'
    $retired = Wait-Observed 'Actor disabled and deleted' { Invoke-AnimationCommand 'one-shot' 'status' } {
        param($s) $s.retired -and $s.emitters -eq $restored.emitters -and !$s.live -and !$s.playing
    } 10
    Assert-Test (!$retired.bytes -and $retired.reaped -eq 263 -and $retired.voiceState -eq 4) 'Actor unload interrupted speech and released both clips' $retired

    # Same bytes, differing only in whether the filename was mapped at launch.
    $slot = Join-Path $privateSounds 'slot.mp3'
    $latePath = Join-Path $privateSounds 'late.mp3'
    Copy-Item -LiteralPath (Join-Path $root 'new.mp3') -Destination "$slot.tmp"
    [IO.File]::Move("$slot.tmp", $slot, $true)
    Copy-Item -LiteralPath $slot -Destination $latePath
    Assert-Test ((Get-FileHash $slot).Hash -eq (Get-FileHash $latePath).Hash) 'MP3 control files match'
    $null = Invoke-AnimationCommand 'one-shot' 'slot'
    $mapped = Wait-OneShot 264 0
    Assert-Test ($mapped.cachedBytes -eq $baseline.cachedBytes) 'MP3 atomically replaced at a pre-mapped path completed' $mapped
    $log = Join-Path $script:Run.logs 'OSF Animation.log'
    $offset = (Get-Item -LiteralPath $log).Length
    $null = Invoke-AnimationCommand 'one-shot' 'late'
    $late = Wait-Observed 'Late MP3 post or file preparation failure' {
        $s = Invoke-AnimationCommand 'one-shot' 'status'
        $s.failed = (Get-Item -LiteralPath $log).Length -gt $offset -and
            [bool](Select-String -LiteralPath $log -SimpleMatch "Temporary media preparation failed 'OSF/OneShot/late.mp3'" -Quiet)
        $s
    } { param($s) $s.failed -or $s.posted -eq 265 }
    $script:Run.lateFilePosted = $late.posted -eq 265
    if ($script:Run.lateFilePosted) { $null = Wait-OneShot 265 0 }
    $null = Invoke-AnimationCommand 'one-shot' 'close'
    Test-VoiceAPI
    Test-MemoryVoice
    $message = "One-shot lifecycle, native memory and Papyrus shared memory passed. MO2 file created after launch posted = $($script:Run.lateFilePosted)."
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
