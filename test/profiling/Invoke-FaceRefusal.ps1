# Dot-sourced by the private profiling runner in a fresh debug-log gameplay launch.
function Read-FaceDiagnosticLog([long]$Offset) {
    $stream = [IO.FileStream]::new($engineLog, 'Open', 'Read', [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
    try {
        if ($stream.Length -lt $Offset) { throw 'Engine log rotated during the face diagnostic.' }
        $stream.Position = $Offset
        $reader = [IO.StreamReader]::new($stream)
        try { $reader.ReadToEnd() } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
}

function Invoke-FaceRefusal {
    $tag = "$($script:Run.id)-face-refusal"
    $result = [ordered]@{ passed=$false; tag=$tag; scene=0; request='qload'; requestSent=$false }
    $initialOffset = (Get-Item -LiteralPath $engineLog).Length
    try {
        $game = Get-OwnedGame
        if (!$game) { throw 'The private diagnostic launch has exited.' }
        $result.process = Get-ProcessIdentity $game
        $root = Assert-ChildPath (Join-Path $script:GameDocuments 'OSFTestingFixture') $script:SaveRoot
        $marker = Read-JsonFile (Join-Path $root '.osf-test-harness.json')
        if (!$marker -or $marker.harnessRoot -ne $script:HarnessRoot) { throw 'Private save ownership marker does not match.' }
        $result.saves = @(Get-ChildItem -LiteralPath $root -Filter '*.sfs' -File | Select-Object -ExpandProperty Name)
        if (!$result.saves.Count -or @($result.saves -like 'Quicksave*').Count) {
            throw 'The refusal fixture requires a baseline save and zero quicksaves in its disposable save directory.'
        }
        $null = Invoke-ConsoleCommand ('cgf "OSFProfileSession.Run" "{0}" 1 "profile.face_refusal" "Holstered"' -f $tag)
        $ready = Wait-Papyrus ('READY\|' + [regex]::Escape($tag) + '\|(-?\d+)\|(\d+)')
        $result.scene = [int]$ready.Groups[1].Value
        if (!$result.scene -or $ready.Groups[2].Value -ne '1') { throw 'The diagnostic player scene did not enter playback.' }
        $scene = '0x{0:x8}' -f $result.scene
        $desired = 'AnimFaceArchetypeEyesClosed'
        $appliedPattern = "\[Face\] applied scene=$scene actor=00000014 role=role0 previous='([^']+)' active='$desired'"
        $appliedLine = Wait-Observed 'owned face applied' {
            [regex]::Match((Read-FaceDiagnosticLog $initialOffset), $appliedPattern).Value
        } { param($line) [bool]$line } 15
        $result.applied = $appliedLine
        $previous = [regex]::Match($appliedLine, $appliedPattern).Groups[1].Value
        if ($previous -eq $desired) { throw 'The fixture already had the requested expression before the scene.' }

        $before = Wait-Observed 'fresh gameplay before quickload' { Get-GameState } {
            param($s) $s.loaded -and !$s.snapshotStale -and $s.pauseRequestCount -eq 0
        }
        $result.tickBefore = $before.tickCount
        $requestOffset = (Get-Item -LiteralPath $engineLog).Length
        # The 1.16.244 qload command sets bit 4 on the normal request pump even with
        # no quicksave. The gameplay F9 binding can stop before submitting any request.
        $null = Invoke-ConsoleCommand 'qload'
        $result.requestSent = $true

        $refusal = '[Save] load refused before dispatch'
        $begin = '[Save] persistence revert before load (SaveLoadEvent begin)'
        $restored = "[Face] restored scene=$scene actor=00000014 previous='$previous' active='$previous'"
        $null = Wait-Observed 'refused quickload' { (Read-FaceDiagnosticLog $requestOffset).Contains($refusal) } { param($seen) $seen } 25
        $observed = Read-FaceDiagnosticLog $requestOffset
        $restoreIndex = $observed.IndexOf($restored, [StringComparison]::Ordinal)
        $beginIndex = $observed.IndexOf($begin, [StringComparison]::Ordinal)
        $refusalIndex = $observed.IndexOf($refusal, [StringComparison]::Ordinal)
        Assert-Test ($restoreIndex -ge 0 -and $beginIndex -gt $restoreIndex -and $refusalIndex -gt $beginIndex) 'Restored the same actor and baseline before persistence reverted and quickload was refused'
        $result.restored = $restored
        $result.refusal = $refusal
        $null = Invoke-ConsoleCommand ('cgf "OSFProfileSession.Probe" "{0}" {1}' -f $tag,$result.scene)
        $probe = Wait-Papyrus ('PROBE\|' + [regex]::Escape($tag) + '\|(-?\d+)\|(true|false)\|(true|false)')
        Assert-Test ($probe.Groups[1].Value -eq '-1' -and $probe.Groups[2].Value -eq 'false') 'The refused-load scene released its player'
        $result.probe = $probe.Value
        $atRefusal = Get-GameState
        $after = Wait-Observed 'gameplay continues after face restoration' { Get-GameState } {
            param($s) $s.loaded -and !$s.snapshotStale -and $s.pauseRequestCount -eq 0 -and $s.tickCount -gt $atRefusal.tickCount
        }
        $identity = Get-ProcessIdentity (Get-OwnedGame)
        Assert-Test ($identity.pid -eq $result.process.pid -and $identity.processStartFileTime -eq $result.process.processStartFileTime) 'The same owned game survived the refused load'
        $result.tickAfter = $after.tickCount
        $result.passed = $true
    } catch {
        $result.error = $_.Exception.Message
        throw
    } finally {
        try {
            $result.log = @((Read-FaceDiagnosticLog $initialOffset) -split '\r?\n' | Where-Object { $_ -match '\[(?:Face|Save|Scene)\]' })
        } catch { $result.logError = $_.Exception.Message }
        Write-JsonFile (Join-Path $runPath 'face-refusal.json') $result
    }
}
