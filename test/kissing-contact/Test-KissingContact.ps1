#requires -Version 7.2
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Vanilla','SFF-Haters','Custom')][string]$Body,
    [Parameter(Mandatory)][string]$AnimationDll,
    [string]$Harness = 'C:\Modding\Starfield\OSF Test Harness',
    [string]$Animation = 'C:\Modding\Starfield\OSF Animation',
    [string]$Pack = 'C:\Modding\Starfield\OSF Motion Packs\packs\snusnu-kissing',
    [string]$MotionFile,
    [string]$ChargenTextures,
    [string]$Output,
    [double]$Tolerance = 0.015,
    [double]$FootTolerance = 0.010,
    [string]$FixtureScript,
    [hashtable]$FixtureOptions,
    [switch]$PrepareOnly
)
$ErrorActionPreference = 'Stop'
$Scenario = 'KissingContact'
. (Join-Path $Harness 'scripts/Common.ps1')
. (Join-Path $Harness 'scripts/Environment.ps1')
. (Join-Path $Harness 'scripts/Reports.ps1')
if (!$Output) { $Output = Join-Path $Animation 'build/kissing-contact' }
$script:ArtifactRoot = [IO.Path]::GetFullPath($Output)
$AnimationDll = (Resolve-Path -LiteralPath $AnimationDll).Path
$profileLabel = $Body
$probeScript = 'OSFKissProbe'
$probeFlags = [int]($Body -eq 'SFF-Haters')
$sceneCaller = 'OSF.StartScene'
if ($Body -eq 'Custom') {
    if (!$FixtureScript -or $FixtureOptions.label -notmatch '^[A-Za-z0-9-]{1,60}$' -or
        $FixtureOptions.probe -notmatch '^[A-Za-z][A-Za-z0-9_]+$') { throw 'Invalid custom kissing fixture.' }
    . (Resolve-Path -LiteralPath $FixtureScript).Path
    $profileLabel = $FixtureOptions.label
    $probeScript = $FixtureOptions.probe
    $probeFlags = [int]$FixtureOptions.flags
    $sceneCaller = $FixtureOptions.sceneCaller
}

function Get-FileEvidence([string]$Path) {
    $item = Get-Item -LiteralPath $Path
    @{path=$item.FullName; bytes=$item.Length; sha256=(Get-FileHash -LiteralPath $item.FullName).Hash}
}

function Get-TextureMembers([string]$Path) {
    $stream = [IO.File]::OpenRead($Path)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        $signature = [Text.Encoding]::ASCII.GetString($reader.ReadBytes(4))
        $version = $reader.ReadUInt32()
        $kind = [Text.Encoding]::ASCII.GetString($reader.ReadBytes(4))
        $count = $reader.ReadUInt32()
        $offset = $reader.ReadUInt64()
        if ($signature -ne 'BTDX' -or $kind -ne 'DX10' -or $count -lt 1 -or $offset -ge $stream.Length) {
            throw "Invalid texture BA2 header in $Path"
        }
        $null = $stream.Seek($offset,'Begin')
        $samples = @()
        $totalDds = 0
        $chargenDds = 0
        for ($i=0; $i -lt $count; $i++) {
            $length = $reader.ReadUInt16()
            $bytes = $reader.ReadBytes($length)
            if (!$length -or $bytes.Length -ne $length) {throw "Truncated BA2 filename in $Path"}
            $member = [Text.Encoding]::UTF8.GetString($bytes)
            if ($member -like '*.dds') {
                $totalDds++
                if ($member -match 'chargen') { $chargenDds++ }
                if ($samples.Count -lt 5) { $samples += $member }
            }
        }
        if (!$totalDds) { throw "No DDS members in $Path" }
        @{version=$version; members=$count; dds=$totalDds; chargenDds=$chargenDds; examples=$samples}
    } finally { $reader.Dispose(); $stream.Dispose() }
}

function Initialize-KissProfile {
    $script:Config.TestProfile = "Kiss $profileLabel $($script:Run.id)"
    $name = $script:Config.TestProfile
    $script:StateRoot = Join-Path $script:Run.path 'state'
    $profileBase = Join-Path $script:Config.MO2 'profiles'
    $script:ProfileRoot = Join-Path $profileBase $name
    $script:SaveRoot = Join-Path $script:GameDocuments ('OSFTestingFixture/' + $script:Run.id)
    $source = Join-Path $profileBase $script:Config.SourceProfile
    New-TemporaryMO2Directory profiles $script:ProfileRoot
    foreach ($file in Get-ChildItem -LiteralPath $source -File) {
        if ($file.Name -notlike '.osf-*') { Copy-Item -LiteralPath $file.FullName -Destination $script:ProfileRoot }
    }
    $owner = @{harnessRoot=$script:HarnessRoot; run=$script:Run.id}
    Write-JsonFile (Join-Path $script:ProfileRoot '.osf-test-harness.json') $owner
    Write-JsonFile (Join-Path $script:SaveRoot '.osf-test-harness.json') $owner
    $originalFixture = $script:FixtureRoot
    $script:FixtureRoot = Join-Path $script:Run.path 'fixture'
    Copy-Tree (Join-Path $originalFixture 'saves') (Join-Path $script:FixtureRoot 'saves')
    Copy-Item -LiteralPath (Join-Path $originalFixture 'fixture.json') -Destination $script:FixtureRoot
    $null = [IO.Directory]::CreateDirectory((Join-Path $script:FixtureRoot 'settings-values'))
    $script:HarnessModName = $name
    $script:AutoLoadModName = $name
    $private = Join-Path $script:ModRoot $name
    New-TemporaryMO2Directory mods $private
    $plugins = Join-Path $private 'SFSE/Plugins'
    $scripts = Join-Path $private 'Scripts'
    $null = [IO.Directory]::CreateDirectory($plugins)
    $null = [IO.Directory]::CreateDirectory($scripts)
    Copy-Item -LiteralPath $AnimationDll -Destination (Join-Path $plugins 'OSF Animation.dll')
    $settingsHost = Join-Path $script:ModRoot 'OSF Testing - Settings/SFSE/Plugins/OSFSettings.dll'
    if (![Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($settingsHost)).Contains('Test harness isolated values:')) {
        throw 'The Settings test host must support isolated values.'
    }
    Copy-Item -LiteralPath $settingsHost -Destination $plugins
    $schemas = Join-Path $plugins 'OSF/Settings/schemas'
    $null = [IO.Directory]::CreateDirectory($schemas)
    foreach ($schema in 'osf.animation.engine.json','osf.animation.align.json') {
        Copy-Item -LiteralPath (Join-Path $Animation "dist/SFSE/Plugins/OSF/Settings/schemas/$schema") -Destination $schemas
    }
    Write-JsonFile (Join-Path $plugins 'OSFSettingsTestHarness.json') @{valuesDir=(Join-Path $script:StateRoot 'settings-values'); translationRegistration=$false}
    Write-JsonFile (Join-Path $script:FixtureRoot 'settings-values/osf.animation.engine.json') @{formatVersion=1;values=@{logLevel='debug'}}
    Copy-Item -LiteralPath (Join-Path $Harness 'build/bin/OSFTestHarness.dll') -Destination $plugins
    Copy-Item -LiteralPath (Join-Path $script:ModRoot 'Auto Load/SFSE/Plugins/AutoStartSFSE.dll') -Destination $plugins
    foreach ($file in Get-ChildItem (Join-Path $Animation 'dist/Scripts') -Filter '*.pex' -File) {
        Copy-Item -LiteralPath $file.FullName -Destination $scripts
    }
    $imports = Join-Path (Split-Path $Animation -Parent) 'PapyrusSource'
    Push-Location -LiteralPath $PSScriptRoot
    try {
        & (Join-Path $script:Config.Game 'Tools/Papyrus Compiler/PapyrusCompiler.exe') 'OSFKissProbe.psc' "-i=.;$Animation/dist/Scripts/Source;$imports" "-o=$scripts" "-f=$imports/Starfield_Papyrus_Flags.flg"
        if ($LASTEXITCODE) { throw 'Kissing probe Papyrus compilation failed.' }
    } finally { Pop-Location }
    $enabled = @($name, 'Address Library for SFSE Plugins')
    $bodyPlugins = @()
    $bodyFiles = @()
    $textureEvidence = @()
    if ($Body -eq 'Custom') {
        $customFixture = Install-KissingFixture $private $FixtureOptions
        $enabled += @($customFixture.mods)
        $bodyPlugins += @($customFixture.plugins)
        $bodyFiles += @($customFixture.bodyFiles)
        $textureEvidence += @($customFixture.textures)
    }
    if ($ChargenTextures -and $Body -ne 'SFF-Haters') { throw '-ChargenTextures applies to the SFF-Haters fixture.' }
    if ($Body -eq 'SFF-Haters') {
        # SFF supplies its own female rig. Haters uses the extended male rig.
        $enabled += @('SF Extended Skeleton - Male', 'Haters Male Replacer Body', 'SFF Body Replacer')
        $bodyPlugins = @('SFF_Body_Replacer.esm','Haters Body.esm')
        $bodyRoots = $enabled | Select-Object -Skip 2 | ForEach-Object { Join-Path $script:ModRoot $_ }
        $bodyFiles = foreach ($root in $bodyRoots) {
            Get-ChildItem -LiteralPath $root -Recurse -File | Where-Object {
                $_.Extension -eq '.esm' -or $_.Name -like '*Main*.ba2' -or $_.Name -in @('skeleton.nif','skeleton_facebones.nif','naked_m.nif')
            } | ForEach-Object { Get-FileEvidence $_.FullName }
        }
        $sffRoot = Join-Path $script:ModRoot 'SFF Body Replacer'
        $textureEvidence = foreach ($part in '01','02','03') {
            $archive = "SFF_Body_Replacer - Textures$part.ba2"
            $texturePath = Join-Path $sffRoot $archive
            $override = $part -eq '02' -and $ChargenTextures
            if ($override) {
                $supplied = Get-Item -LiteralPath $ChargenTextures
                if ($supplied.PSIsContainer -or $supplied.Name -ne $archive) { throw "Expected extracted $archive." }
                $texturePath = Join-Path $private $archive
                Copy-Item -LiteralPath $supplied.FullName -Destination $texturePath
            }
            $present = Test-Path -LiteralPath $texturePath -PathType Leaf
            $receipt = @{archive=$archive; present=$present; privateOverride=[bool]$override}
            if ($present) {
                $receipt.file = Get-FileEvidence $texturePath
                $receipt.contents = Get-TextureMembers $texturePath
                if ($override) {
                    $receipt.input = Get-FileEvidence $supplied.FullName
                    if ($receipt.input.sha256 -ne $receipt.file.sha256) {throw 'Private Chargen archive copy mismatch.'}
                }
            }
            $receipt
        }
    }
    foreach ($entry in $enabled) { if (!(Test-Path -LiteralPath (Join-Path $script:ModRoot $entry))) {throw "Missing mod: $entry"} }
    $modList = @($enabled | ForEach-Object {'+' + $_})
    $modList += @(Get-Content (Join-Path $source 'modlist.txt') | Where-Object {$_ -match '^[+-]' -and $_.Substring(1) -notin $enabled} | ForEach-Object {'-' + $_.Substring(1)})
    [IO.File]::WriteAllLines((Join-Path $script:ProfileRoot 'modlist.txt'),[string[]]$modList)
    foreach ($list in @('plugins.txt','loadorder.txt')) {
        $lines = @(Get-Content (Join-Path $source $list) | Where-Object { $_.TrimStart('*') -match '^(ShatteredSpace|BlueprintShips-.+|SFBGS[A-Z0-9]+)\.esm$' })
        $lines += @($bodyPlugins | ForEach-Object { if ($list -eq 'plugins.txt') { '*'+$_ } else { $_ } })
        [IO.File]::WriteAllLines((Join-Path $script:ProfileRoot $list),[string[]]$lines)
    }
    $settings = Join-Path $script:ProfileRoot 'settings.ini'
    Set-IniValue $settings 'General' 'LocalSaves' 'false'
    Set-IniValue $settings 'General' 'LocalSettings' 'true'
    Set-IniValue $settings 'custom_overwrites' ($script:Config.Executable.Replace(' ','%20')) $name
    foreach ($ini in @('Starfield.ini','StarfieldCustom.ini')) {
        Set-IniValue (Join-Path $script:ProfileRoot $ini) 'General' 'sLocalSavePath' ([IO.Path]::GetRelativePath($script:GameDocuments,$script:SaveRoot)+'\')
    }
    $custom = Join-Path $script:ProfileRoot 'StarfieldCustom.ini'
    Set-IniValue $custom 'Papyrus' 'bEnableLogging' '1'
    Set-IniValue $custom 'Papyrus' 'bEnableTrace' '1'
    Set-IniValue $custom 'Camera' 'bDisableAutoVanityMode' '1'
    Set-IniValue $custom 'Camera' 'fFPWorldFOV' '55'
    foreach ($key in 'bSaveOnPause','bSaveOnTravel','bSaveOnWait','bSaveOnRest') {
        Set-IniValue (Join-Path $script:ProfileRoot 'StarfieldPrefs.ini') 'GamePlay' $key '0'
    }
    $manifest = Read-JsonFile (Join-Path $Pack 'pack.json')
    $clipFiles = foreach ($clip in $manifest.source.clips) {
        $src = Join-Path $script:ModRoot ($manifest.source.mo2Mod+'/'+$clip.file)
        $dst = Join-Path $private $clip.file
        $null = [IO.Directory]::CreateDirectory((Split-Path $dst -Parent))
        Copy-Item -LiteralPath $src -Destination $dst
        $evidence = Get-FileEvidence $dst
        if ($evidence.sha256 -ne $clip.sha256) { throw "Source clip differs from pack: $($clip.file)" }
        $evidence
    }
    $motionPath = 'OSF/snusnu-kissing/kissing.osf.json'
    $asset = if ($MotionFile) { (Resolve-Path -LiteralPath $MotionFile).Path } else { Join-Path $Pack ('Data/'+$motionPath) }
    $dst = Join-Path $private $motionPath
    $null = [IO.Directory]::CreateDirectory((Split-Path $dst -Parent))
    Copy-Item -LiteralPath $asset -Destination $dst
    $motion = Read-JsonFile $asset
    $overrides = Join-Path $script:GameDocuments 'SFSE/OSF/alignment-overrides.json'
    if ((Test-Path -LiteralPath $overrides) -and (Select-String -LiteralPath $overrides -Pattern 'osf_(snusnu|kiss_control)/kiss[23]' -Quiet)) {
        throw 'A previously saved manual correction covers the test node. Use isolated motion IDs before comparing this cast.'
    }
    $script:ExpectedFeet = @{}
    foreach ($node in $motion.nodes) {
        $alignment = $node.stages[0].contactAlignment
        if ($alignment -and $alignment.ContainsKey('plantedFeet')) {
            $script:ExpectedFeet[$node.id] = $alignment.plantedFeet.Count
        }
        $node.id = 'osf_kiss_control/'+($node.id.Split('/')[-1])
        if (!$node.stages[0].ContainsKey('contactAlignment')) { throw 'Candidate pack lacks the stage contact annotation.' }
        $node.stages[0].contactAlignment.maxDistance = 0
    }
    Write-JsonFile (Join-Path (Split-Path $dst -Parent) 'control.osf.json') $motion
    $baseRoots = @((Join-Path $script:Config.MO2 'overwrite'),(Join-Path $script:Config.Game 'Data'),(Join-Path $script:GameDocuments 'Data'))
    $checkPaths = @('meshes/actors/human/characterassets/skeleton.nif','meshes/actors/human/characterassets/female/skeleton.nif','meshes/actors/human/mesh/naked_body/naked_f.nif','meshes/actors/human/mesh/naked_body/naked_m.nif')
    $checkPaths += @('01','02','03' | ForEach-Object { "SFF_Body_Replacer - Textures$_.ba2" })
    foreach ($base in $baseRoots) {
        foreach ($rel in $checkPaths) { if (Test-Path -LiteralPath (Join-Path $base $rel)) { throw "Uncontrolled body asset in $base at $rel" } }
    }
    foreach ($file in Get-ChildItem -LiteralPath $private -Recurse -File) {
        $relative = [IO.Path]::GetRelativePath($private,$file.FullName)
        if (Test-Path -LiteralPath (Join-Path $baseRoots[0] $relative)) {throw "Shared overwrite shadows pilot: $relative"}
    }
    Write-JsonFile (Join-Path $script:Run.path 'inputs.json') @{
        profile=$name; body=$Body; animation=Get-FileEvidence $AnimationDll; motion=Get-FileEvidence $asset
        settingsHost=Get-FileEvidence $settingsHost; probe=Get-FileEvidence (Join-Path $PSScriptRoot 'OSFKissProbe.psc'); runner=Get-FileEvidence $PSCommandPath
        sffTextureArchives=@($textureEvidence)
        clips=$clipFiles; bodyFiles=@($bodyFiles); bodyPlugins=$bodyPlugins; saveDirectory=$script:SaveRoot
        femaleRig=$(if ($Body -eq 'Custom') {$customFixture.femaleRig} elseif ($Body -eq 'SFF-Haters') {'SFF bundled'} else {'vanilla'}); sceneCaller=$sceneCaller; actorA='Starfield.esm|0x5986';actorB='Starfield.esm|0x5788'
    }
}

function Get-ProbeLog {
    $path = Join-Path $script:GameDocuments 'Logs/Script/User/OSFKissProbe.0.log'
    if (Test-Path -LiteralPath $path) {
        try {
            $stream = [IO.File]::Open($path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try {
                $reader = [IO.StreamReader]::new($stream)
                try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
            } finally { $stream.Dispose() }
        } catch [IO.IOException] { return '' }
    }
    return ''
}

function Get-FreshContacts([string]$Path,[long]$Offset,[string]$Pattern) {
    $share = [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete
    $stream = [IO.File]::Open($Path,'Open','Read',$share)
    try {
        if ($stream.Length -lt $Offset) {throw 'The Animation log changed identity during a test case.'}
        $null = $stream.Seek($Offset,'Begin')
        $reader = [IO.StreamReader]::new($stream)
        try {
            $text = $reader.ReadToEnd()
            $samples = @([regex]::Matches($text,$Pattern) | ForEach-Object {
                $sample = @{playback=[int64]$_.Groups[1].Value;phase=[double]$_.Groups[2].Value;error=[double]$_.Groups[3].Value;unaidedError=[double]$_.Groups[4].Value}
                if ($_.Groups[5].Success) {
                    $sample.feet = [int]$_.Groups[5].Value
                    $sample.footMaxError = [double]$_.Groups[6].Value
                }
                $sample
            })
            @{samples=$samples}
        } finally { $reader.Dispose() }
    } finally { $stream.Dispose() }
}

function Wait-ProbeToken([string]$Token,[string]$Action) {
    $null = Wait-Observed "$Action $Token" {Get-ProbeLog} {
        param($value)
        if ($value -match ('REFUSED\|'+$Token+'\|([^\r\n]+)')) { throw "Papyrus refused: $($Matches[1])" }
        return $value.Contains("$Action|$Token")
    } 55
}

function Save-RenderedCapture([string]$Name) {
    # Moving the observer can fade out a frame even while the game reports loaded.
    Add-Type -AssemblyName System.Drawing
    for ($attempt = 1; $attempt -le 12; $attempt++) {
        Start-Sleep -Milliseconds 900
        $path = Save-Capture $Name
        $bitmap = [Drawing.Bitmap]::new($path)
        try {
            $lit = 0
            foreach ($row in 2..8) {
                foreach ($col in 2..8) {
                    $pixel = $bitmap.GetPixel([int]($bitmap.Width * $col / 10),[int]($bitmap.Height * $row / 10))
                    if ([Math]::Max($pixel.R,[Math]::Max($pixel.G,$pixel.B)) -gt 45) { $lit++ }
                }
            }
        } finally { $bitmap.Dispose() }
        if ($lit -gt 12) { return }
    }
    throw "Camera did not produce a lit gameplay frame for $Name."
}

function Measure-Node([string]$Node,[bool]$Scaled) {
    $token = [guid]::NewGuid().ToString('N')
    $log = Join-Path $script:Run.logs 'OSF Animation.log'
    $offset = (Get-Item -LiteralPath $log).Length
    $null = Invoke-ConsoleCommand ('cgf "'+$probeScript+'.Begin" '+$token+' "'+$Node+'" '+$probeFlags+' '+[int]$Scaled)
    try {
        Wait-ProbeToken $token 'ACTIVE'
        $pattern = '\[ContactObserved\] node='+[regex]::Escape($Node)+' playback=(\d+) phase=([\d.]+) error=([\d.]+) unaidedError=([\d.]+)(?: feet=(\d+) footMaxError=([\d.]+))?'
        $null = Wait-Observed "First contact observation for $Node" {Get-FreshContacts $log $offset $pattern} {param($s) $s.samples.Count -ge 1} 45
        $capture = $Node.Replace('/','-')
        if ($Scaled) { $capture += '-scaled' }
        $null = Save-Capture ($capture+'-contact')
        Start-Sleep -Milliseconds 1500
        $null = Save-Capture ($capture+'-later')
        $found = Wait-Observed "Repeated contact on $Node" {Get-FreshContacts $log $offset $pattern} {param($s) $s.samples.Count -ge 2} 45
        $samples = $found.samples
        $null = Save-Capture ($capture+'-next-loop')
        if ($Scaled) {
            $null = Invoke-ConsoleCommand ('cgf "OSFKissProbe.FrameWide" '+$token)
            Wait-ProbeToken $token 'WIDE'
            Save-RenderedCapture ($capture+'-full-body')
        }
        $castLine = [regex]::Match((Get-ProbeLog),'CAST\|'+$token+'\|[^\r\n]+').Value
        if (!$castLine) { throw "Missing actor/scale evidence for $Node" }
        $result = @{node=$Node; cast=$castLine; scaled=$Scaled; samples=$samples; worst=($samples.error | Measure-Object -Maximum).Maximum}
        if ($Body -eq 'Custom') { $result.admission = Read-KissingFixtureAdmission $token $Node $FixtureOptions }
        Write-JsonFile (Join-Path $script:Run.path ($capture+'.json')) $result
        return $result
    } catch {
        $failure = $_
        try { $null = Save-Capture ($Node.Replace('/','-')+'-failed') } catch { Write-Warning "Failure capture: $_" }
        throw $failure
    } finally {
        $null = Invoke-ConsoleCommand ('cgf "'+$probeScript+'.EndCase" '+$token)
        Wait-ProbeToken $token 'RELEASED'
        [IO.File]::WriteAllText((Join-Path $script:Run.path 'papyrus.log'),(Get-ProbeLog))
    }
}

$lock = [IO.File]::Open((Join-Path $script:StateRoot 'runner.lock'),'OpenOrCreate','ReadWrite','None')
$outcome = 'blocked'
$message = 'Setup did not complete.'
try {
    if (@(Get-GameProcess).Count -or (Get-Process ModOrganizer -ErrorAction SilentlyContinue)) { throw 'Another game or MO2 session is in use.' }
    $null = Start-RunArtifacts "Kiss-$profileLabel"
    Initialize-KissProfile
    if ($PrepareOnly) {
        $outcome = 'passed'
        $message = 'Preflight staged the isolated profile and matching clips. No game was launched.'
        return
    }
    $null = Start-TestGame -RequiredTestMods @($script:HarnessModName)
    $loaded = @((Get-OwnedGame).Modules | Where-Object ModuleName -eq 'OSF Animation.dll')
    if ($loaded.Count -ne 1 -or (Get-FileHash -LiteralPath $loaded[0].FileName).Hash -ne (Get-FileHash -LiteralPath $AnimationDll).Hash) { throw 'Loaded Animation DLL mismatch.' }
    $script:Run.loadedAnimation = Get-FileEvidence $loaded[0].FileName
    $settingsPath = Join-Path $script:Run.logs 'OSF Settings.log'
    $privateDirectory = Join-Path $script:StateRoot 'settings-values'
    $null = Wait-Observed 'Settings uses this isolated values directory' {
        if (Test-Path -LiteralPath $settingsPath) { Get-Content -Raw -LiteralPath $settingsPath }
    } { param($logText) $logText -and $logText.Contains("Test harness isolated values: $privateDirectory") } 15
    $null = Wait-Observed 'Animation applied the configured debug log level' {
        Get-Content -Raw -LiteralPath (Join-Path $script:Run.logs 'OSF Animation.log')
    } { param($logText) $logText -and $logText.Contains("[Config] log level set to 'debug'") } 15
    $outcome = 'failed'
    if ($Body -eq 'Custom' -and (Get-Command Initialize-KissingFixtureCast -ErrorAction SilentlyContinue)) {
        Initialize-KissingFixtureCast $FixtureOptions
        if ($FixtureOptions.ContainsKey('appearanceOnly') -and $FixtureOptions.appearanceOnly) {
            $outcome = 'passed'
            $message = 'The pre-playback idle reference was captured. Inspect the images for appearance.'
            return
        }
    }
    $results = foreach ($caseSpec in @(@{id='kiss2';scaled=$false},@{id='kiss3';scaled=$false},@{id='kiss2';scaled=$true})) {
        $motion = $caseSpec.id
        $baseline = Measure-Node ('osf_kiss_control/'+$motion) $caseSpec.scaled
        $aligned = Measure-Node ('osf_snusnu/'+$motion) $caseSpec.scaled
        if (($Body -eq 'SFF-Haters' -or $Body -eq 'Custom') -and $motion -eq 'kiss3') {
            foreach ($view in @('side','close')) {
                $token = [guid]::NewGuid().ToString('N')
                $null = Invoke-ConsoleCommand ('cgf "OSFKissProbe.FrameIdle" '+$token+' '+[int]($view -eq 'close'))
                Wait-ProbeToken $token 'IDLE'
                Save-RenderedCapture ('post-kiss3-idle-'+$view)
            }
        }
        $comparison = @{motion=$motion; scaled=$caseSpec.scaled; baseline=$baseline; aligned=$aligned; withinTolerance=($aligned.worst -le $Tolerance); tolerance=$Tolerance}
        if ($script:ExpectedFeet.ContainsKey($aligned.node)) {
            $expected = $script:ExpectedFeet[$aligned.node]
            $missed = @($aligned.samples | Where-Object { !$_.ContainsKey('feet') -or $_.feet -ne $expected -or $_.footMaxError -gt $FootTolerance })
            $comparison.plantedFeet = @{expected=$expected; withinTolerance=($missed.Count -eq 0); tolerance=$FootTolerance}
        }
        $comparison
    }
    Write-JsonFile (Join-Path $script:Run.path 'comparison.json') $results
    $outcome = 'failed'
    foreach ($case in $results) {
        Assert-Test ($case.withinTolerance -and $case.aligned.worst -le $case.baseline.worst + 0.0001) "$($case.motion) residual is within tolerance and no worse than control" $case
        if ($case.ContainsKey('plantedFeet')) {
            Assert-Test $case.plantedFeet.withinTolerance "$($case.motion) observed both planted feet within tolerance" $case
        }
    }
    $outcome = 'passed'
    $message = 'Contact marker comparisons passed. Review Kiss 2 lip contact and Kiss 3 authored spacing and hand placement in the retained captures.'
} catch {
    $message = $_.Exception.Message
    Write-Warning $_.ScriptStackTrace
} finally {
    try {
        if ($script:Session) { Stop-TestGame }
        if ($script:Run) { Finish-RunArtifacts $outcome $message }
    } finally { $lock.Dispose() }
}
if ($outcome -ne 'passed') { throw $message }
