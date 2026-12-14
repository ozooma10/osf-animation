#requires -Version 7.2
# Build and package privately; -SkipBuild requires current engine and browser production receipts.
[CmdletBinding()]
param(
    [ValidatePattern('^[0-9]+\.[0-9]+\.[0-9]+$')] [string] $Version,
    [ValidatePattern('^[A-Za-z0-9.-]*$')] [string] $Tag = '',
    [ValidateSet('releasedbg')] [string] $DllFlavor = 'releasedbg',
    [switch] $SkipBuild,
    [switch] $CompilePapyrus,
    [switch] $IncludePdb,
    [ValidateRange(1,64)][int] $Jobs = 4,
    [string] $OutDir = "$PSScriptRoot\out",
    [string] $ResultPath = ''
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'ReleaseValidation.ps1')
$OutDir = [IO.Path]::GetFullPath($OutDir)

function Step($m) { Write-Host "==> $m" -ForegroundColor Cyan }
function Warn($m) { Write-Host "!!  $m" -ForegroundColor Yellow }
function Die($m)  { throw $m }

if (-not $Version) {
    $m = Select-String -Path (Join-Path $repo 'xmake.lua') -Pattern 'set_version\("([^"]+)"\)' | Select-Object -First 1
    if (-not $m) { Die 'Could not parse set_version from xmake.lua; pass -Version explicitly.' }
    $Version = $m.Matches[0].Groups[1].Value
}
$verLabel = $Version
if ($Tag) { $verLabel += "-$Tag" }
Step "Packaging OSF Animation v$verLabel  (flavor=$DllFlavor)"

$dll = Join-Path $repo "build/windows/x64/releasedbg/OSF Animation.dll"
$pdb = [IO.Path]::ChangeExtension($dll, 'pdb')
$browserDll = Join-Path $repo "build/windows/x64/releasedbg/OSF Animation Browser.dll"
$browserPdb = [IO.Path]::ChangeExtension($browserDll, 'pdb')
$dist = Join-Path $repo 'dist'
# OSFTest is dev-only and never ships.
$apiScripts = @('OSF', 'OSFTypes', 'OSFAdvanced', 'OSFVoice')
if ($CompilePapyrus) {
    $pc = 'C:\Program Files (x86)\Steam\steamapps\common\Starfield\Tools\Papyrus Compiler\PapyrusCompiler.exe'
    if (-not (Test-Path $pc)) { Die "-CompilePapyrus: compiler not found at $pc" }
    Step 'Compiling Papyrus (dist/Scripts/Source -> dist/Scripts)'
    # Keep options aligned with AGENTS.md and .vscode/tasks.json.
    & $pc (Join-Path $repo 'dist\Scripts\Source') `
        -i="$repo\dist\Scripts\Source;C:\Modding\Starfield\PapyrusSource" `
        -o="$repo\dist\Scripts" -f='C:\Modding\Starfield\PapyrusSource\Starfield_Papyrus_Flags.flg' -all
    if ($LASTEXITCODE -ne 0) { Die 'Papyrus compile failed.' }
}
Test-ReleasePapyrus $repo
if (-not $SkipBuild) {
    & (Join-Path $repo 'tools/BuildProduction.ps1')
    & (Join-Path $repo 'tools/BuildBrowserAddon.ps1') -NoDeploy -Jobs $Jobs
}
$engineReceipt = Test-ReleaseBuildReceipt $repo 'engine'
$browserReceipt = Test-ReleaseBuildReceipt $repo 'browser'
& (Join-Path $repo 'tools/Test-BrowserBoundary.ps1')
$actualVersion = [regex]::Match((Get-Content (Join-Path $repo 'xmake.lua') -Raw), 'set_version\("([^"\r\n]+)"\)').Groups[1].Value
if ($Version -cne $actualVersion) { throw 'Archive version must match the built plugin version.' }

$view = Join-Path $repo 'build\osfui-animation-browser\SFSE\Plugins\OSF\UI\views\osf.animation'
$browserView = Join-Path $view 'browser'
foreach ($name in 'index.html', 'manifest.json') {
    if (-not (Test-Path -LiteralPath (Join-Path $browserView $name))) { Die "Browser build missing $name." }
}

$stage = Join-Path $repo ('build/packages/release-' + [guid]::NewGuid().ToString('N'))
$core = "$stage\Core"
@("$core\SFSE\Plugins", "$core\Scripts\Source") |
    ForEach-Object { New-Item -ItemType Directory -Force -Path $_ | Out-Null }

Step 'Staging Core (DLL + Papyrus API + internal scenes)'
Copy-Item $dll "$core\SFSE\Plugins\"
if ($IncludePdb) {
    if (-not (Test-Path $pdb)) { Die "-IncludePdb: $pdb not found." }
    Copy-Item $pdb "$core\SFSE\Plugins\"
}
foreach ($s in $apiScripts) {
    Copy-Item "$dist\Scripts\$s.pex" "$core\Scripts\"
    Copy-Item "$dist\Scripts\Source\$s.psc" "$core\Scripts\Source\"
}

# License docs a GPL distribution must carry; kept in the plugin folder, off the Data root.
$docDst = "$core\SFSE\Plugins\OSF Animation"
New-Item -ItemType Directory -Force -Path $docDst | Out-Null
foreach ($doc in 'LICENSE', 'EXCEPTIONS', 'THIRD_PARTY.md') {
    $src = Join-Path $repo $doc
    if ($doc -ne 'THIRD_PARTY.md' -and -not (Test-Path -LiteralPath $src)) {
        Die "Required license document is missing: $doc"
    }
    if (Test-Path $src) { Copy-Item $src $docDst } else { Warn "doc '$doc' not found — omitted." }
}

# Ship the engine schema. OSF Settings stores player values separately.
$schemasDst = "$core\SFSE\Plugins\OSF\Settings\schemas"
New-Item -ItemType Directory -Force -Path $schemasDst | Out-Null
Copy-Item "$dist\SFSE\Plugins\OSF\Settings\schemas\osf.animation.engine.json" $schemasDst
New-Item -ItemType Directory -Force -Path "$core\OSF" | Out-Null

# System scenes: "solo" backs OSF.Health, "pair" is the smoke test. Always shipped.
Copy-Item "$dist\OSF\internal.osf.json" "$core\OSF\internal.osf.json"

Step 'Staging optional Browser addon, starter poses, library, and emotes'
$browserStage = Join-Path $stage 'Browser'
$viewTarget = Join-Path $browserStage 'SFSE\Plugins\OSF\UI\views'
New-Item -ItemType Directory -Force -Path $viewTarget | Out-Null
Copy-Item -LiteralPath $view -Destination $viewTarget -Recurse
Copy-Item -LiteralPath $browserDll -Destination (Join-Path $browserStage 'SFSE\Plugins')
if ($IncludePdb) {
    if (-not (Test-Path $browserPdb)) { Die "-IncludePdb: $browserPdb not found." }
    Copy-Item -LiteralPath $browserPdb -Destination (Join-Path $browserStage 'SFSE\Plugins')
}
$browserSchemas = Join-Path $browserStage 'SFSE\Plugins\OSF\Settings\schemas'
New-Item -ItemType Directory -Force -Path $browserSchemas | Out-Null
Copy-Item -LiteralPath (Join-Path $repo 'build\osfui-animation-browser\SFSE\Plugins\OSF\Settings\schemas\osf.animation.browser.json') -Destination $browserSchemas

$browserDocs = Join-Path $browserStage 'SFSE\Plugins\OSF Animation Browser'
New-Item -ItemType Directory -Force -Path $browserDocs | Out-Null
foreach ($doc in 'LICENSE', 'EXCEPTIONS', 'THIRD_PARTY.md') {
    $src = Join-Path $repo $doc
    if ($doc -ne 'THIRD_PARTY.md' -and -not (Test-Path -LiteralPath $src)) {
        Die "Required license document is missing: $doc"
    }
    if (Test-Path -LiteralPath $src) { Copy-Item -LiteralPath $src -Destination $browserDocs }
}

$vanilla = Join-Path $dist 'OSF\vanilla'
$photoMode = Get-Item -LiteralPath (Join-Path $vanilla 'vanilla-photomode.osf.json')
$starter = Join-Path $browserStage 'OSF\vanilla'
New-Item -ItemType Directory -Force -Path $starter | Out-Null
Copy-Item -LiteralPath $photoMode.FullName -Destination $starter

$packs = @(Get-ChildItem -LiteralPath $vanilla -Filter '*.osf.json' -File | Where-Object Name -ne $photoMode.Name)
if ($packs.Count -lt 20) { Die "Vanilla animation library is incomplete ($($packs.Count) packs)." }
$library = Join-Path $stage 'Library\OSF\vanilla'
New-Item -ItemType Directory -Force -Path $library | Out-Null
$packs | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $library }

$emotes = Join-Path $dist 'OSF\immersion\emotes.osf.json'
if (-not (Test-Path -LiteralPath $emotes)) { Die 'The emote pack is missing.' }
$immersion = Join-Path $stage 'Immersion\OSF\immersion'
New-Item -ItemType Directory -Force -Path $immersion | Out-Null
Copy-Item -LiteralPath $emotes -Destination $immersion

Copy-Item "$PSScriptRoot\fomod" "$stage\fomod" -Recurse
$infoPath = "$stage\fomod\info.xml"
$mver = ($verLabel -replace '[^0-9.].*$', '')   # 1.1.0-beta -> 1.1.0
(Get-Content $infoPath -Raw) -replace '<Version\b.*?</Version>', "<Version MachineVersion=`"$mver`">$verLabel</Version>" |
    Set-Content $infoPath -Encoding UTF8

Step 'Verifying staged payload'
$coreRequired = @(
    'Core/SFSE/Plugins/OSF Animation.dll',
    'Core/Scripts/OSF.pex', 'Core/Scripts/OSFTypes.pex', 'Core/Scripts/OSFAdvanced.pex', 'Core/Scripts/OSFVoice.pex',
    'Core/Scripts/Source/OSF.psc', 'Core/Scripts/Source/OSFTypes.psc', 'Core/Scripts/Source/OSFAdvanced.psc', 'Core/Scripts/Source/OSFVoice.psc',
    'Core/SFSE/Plugins/OSF/Settings/schemas/osf.animation.engine.json',
    'Core/SFSE/Plugins/OSF Animation/LICENSE',      # GPL-3.0 text (required to distribute)
    'Core/SFSE/Plugins/OSF Animation/EXCEPTIONS',   # GPL 7 modding/linking exception
    'Core/OSF/internal.osf.json'
)
$browserRequired = @(
    'Browser/SFSE/Plugins/OSF Animation Browser.dll',
    'Browser/SFSE/Plugins/OSF/Settings/schemas/osf.animation.browser.json',
    'Browser/SFSE/Plugins/OSF/UI/views/osf.animation/browser/index.html',
    'Browser/SFSE/Plugins/OSF/UI/views/osf.animation/browser/manifest.json',
    'Browser/SFSE/Plugins/OSF Animation Browser/LICENSE',
    'Browser/SFSE/Plugins/OSF Animation Browser/EXCEPTIONS',
    'Browser/OSF/vanilla/vanilla-photomode.osf.json'
)
$fomodRequired = @(
    'fomod/ModuleConfig.xml', 'fomod/info.xml', 'fomod/images/header.jpg'
)
$required = $coreRequired + $browserRequired + @('Immersion/OSF/immersion/emotes.osf.json') + $fomodRequired
$missing = $required | Where-Object { -not (Test-Path (Join-Path $stage $_)) }
if ($missing) { Die ("Staged archive is missing required files:`n    " + ($missing -join "`n    ")) }
if (Test-Path "$core\SFSE\Plugins\OSF\UI\views\osf.animation") {
    Die 'The browser view leaked into Core.'
}
if (-not (Get-ChildItem (Join-Path $viewTarget 'osf.animation') -Recurse -Filter '*.js' -File)) {
    Die 'The browser has no generated JavaScript.'
}
if (Get-ChildItem $stage -Recurse -Filter '*.map' -File) { Die 'A source map leaked into the archive.' }
if (Get-ChildItem $stage -Recurse -Include 'OSFTest.pex', 'OSFTest.psc' -ErrorAction SilentlyContinue) {
    Die 'OSFTest leaked into the stage — it is dev-only and must not ship.'
}
$dlls = @(Get-ChildItem $stage -Recurse -Filter '*.dll' -File | ForEach-Object { [IO.Path]::GetRelativePath($stage, $_.FullName).Replace('\','/') })
$expectedDlls = @('Browser/SFSE/Plugins/OSF Animation Browser.dll', 'Core/SFSE/Plugins/OSF Animation.dll')
if ($dlls.Count -ne $expectedDlls.Count -or @(Compare-Object $dlls $expectedDlls -CaseSensitive).Count) {
    Die ("Unexpected DLL set in stage: " + ($dlls -join ', '))
}

# A missing <folder source> makes the FOMOD silently install nothing for that option.
[xml]$mc = Get-Content (Join-Path $stage 'fomod\ModuleConfig.xml')
$fomodSources = @($mc.SelectNodes('//folder/@source') | ForEach-Object { $_.Value } | Select-Object -Unique)
$badSources = $fomodSources | Where-Object { -not (Test-Path (Join-Path $stage $_)) }
if ($badSources) { Die ("ModuleConfig.xml references missing folder(s): " + ($badSources -join ', ')) }

$coreAllowed = $coreRequired + @('Core/SFSE/Plugins/OSF Animation/THIRD_PARTY.md')
if ($IncludePdb) { $coreAllowed += 'Core/SFSE/Plugins/OSF Animation.pdb' }
$browserFixedAllowed = $browserRequired + @('Browser/SFSE/Plugins/OSF Animation Browser/THIRD_PARTY.md')
if ($IncludePdb) { $browserFixedAllowed += 'Browser/SFSE/Plugins/OSF Animation Browser.pdb' }
$libraryAllowed = @($packs | ForEach-Object { "Library/OSF/vanilla/$($_.Name)" })
$immersionAllowed = @('Immersion/OSF/immersion/emotes.osf.json')

$installedDestinations = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($file in Get-ReleaseFileHashes $stage) {
    $p = $file.path
    if ($p.StartsWith('Core/', [StringComparison]::Ordinal)) {
        if ($p -cnotin $coreAllowed) { Die "Unexpected Core payload: $p" }
        $dest = $p.Substring('Core/'.Length)
    } elseif ($p.StartsWith('Browser/', [StringComparison]::Ordinal)) {
        $isViewAsset = $p.StartsWith('Browser/SFSE/Plugins/OSF/UI/views/osf.animation/', [StringComparison]::Ordinal) -and
            ($p -notlike '*.dll') -and ($p -notlike '*.pex') -and ($p -notlike '*.map')
        if (-not $isViewAsset -and ($p -cnotin $browserFixedAllowed)) { Die "Unexpected Browser payload: $p" }
        $dest = $p.Substring('Browser/'.Length)
    } elseif ($p.StartsWith('Library/', [StringComparison]::Ordinal)) {
        if ($p -cnotin $libraryAllowed) { Die "Unexpected Library payload: $p" }
        $dest = $p.Substring('Library/'.Length)
    } elseif ($p.StartsWith('Immersion/', [StringComparison]::Ordinal)) {
        if ($p -cnotin $immersionAllowed) { Die "Unexpected Immersion payload: $p" }
        $dest = $p.Substring('Immersion/'.Length)
    } elseif ($p.StartsWith('fomod/', [StringComparison]::Ordinal)) {
        if ($p -cnotin $fomodRequired) { Die "Unexpected FOMOD payload: $p" }
        continue
    } else {
        Die "Unexpected release payload: $p"
    }
    if (-not $installedDestinations.Add($dest)) { Die "Installer options collide at destination path: $dest" }
}

$null = Test-ReleaseBuildReceipt $repo 'engine'
$null = Test-ReleaseBuildReceipt $repo 'browser'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$zip = Join-Path $OutDir "OSF Animation v$verLabel.zip"
Write-ReleaseArchive $stage $zip @($engineReceipt, $browserReceipt) $ResultPath $repo
