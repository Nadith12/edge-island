param(
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

$Version = '1.5.10'
$Release = Join-Path $PSScriptRoot 'release'
$AppZip = Join-Path $Release "EdgeIsland-$Version-win64.zip"
$SourceZip = Join-Path $Release "EdgeIsland-$Version-source.zip"

$header = Get-Content 'src/version.h' -Raw
$manifest = Get-Content 'package/AppxManifest.xml' -Raw
$packageScript = Get-Content 'package/DesktopSetup.cs' -Raw
$resourceScript = Get-Content 'src/version.rc' -Raw
$readme = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'README.md'), [Text.Encoding]::UTF8)
if ($header -notmatch ('EDGE_ISLAND_VERSION L"' + [regex]::Escape($Version) + '"')) { throw "src/version.h does not report $Version" }
if ($header -notmatch ('EDGE_ISLAND_VERSION_4 L"' + [regex]::Escape($Version) + '\.0"')) { throw "src/version.h does not report $Version.0" }
if ($manifest -notmatch ('Version="' + [regex]::Escape($Version) + '\.0"')) { throw "AppxManifest.xml does not use $Version.0" }
if ($packageScript -notmatch ('AssemblyInformationalVersion\("' + [regex]::Escape($Version) + '"\)')) { throw "DesktopSetup.cs does not report $Version" }
if ($resourceScript -notmatch ('FILEVERSION\s+' + [regex]::Escape(($Version -replace '\.', ',')))) { throw "version.rc does not report $Version" }
if ($readme -notmatch ('EdgeIsland-' + [regex]::Escape($Version) + '-win64\.zip')) { throw "README.md does not name the $Version installer archive" }
if ($readme -notmatch ('EdgeIsland-' + [regex]::Escape($Version) + '-source\.zip')) { throw "README.md does not name the $Version source archive" }
if ($readme -notmatch ('Edge Island ' + [regex]::Escape($Version) + '\*\*')) { throw "README.md does not report Edge Island $Version" }

$four = [regex]::Escape("$Version.0")
$numeric = [regex]::Escape(($Version -replace '\.', ',') + ',0')
if ($header -notmatch ('EDGE_ISLAND_VERSION_A "' + [regex]::Escape($Version) + '"') -or
    $packageScript -notmatch ('AssemblyFileVersion\("' + $four + '"\)') -or
    $resourceScript -notmatch ('FILEVERSION\s+' + $numeric + '\b') -or
    $resourceScript -notmatch ('PRODUCTVERSION\s+' + $numeric + '\b') -or
    $resourceScript -notmatch ('"FileVersion",\s*"' + $four + '\\0"') -or
    $resourceScript -notmatch ('"ProductVersion",\s*"' + [regex]::Escape($Version) + '\\0"')) {
    throw "Binary version fields must match $Version.0"
}
if ($VerifyOnly) {
    Write-Host "Version $Version matches the app, setup, manifest, version resource and README."
    return
}

function Confirm-ReleaseSource {
    $root = git rev-parse --show-toplevel
    if ($LASTEXITCODE -or !$root -or ([IO.Path]::GetFullPath($root) -ne $PSScriptRoot)) {
        throw 'Run a full release only from the repository root.'
    }
    $dirty = git status --porcelain --untracked-files=all
    if ($LASTEXITCODE -or $dirty) { throw "Commit source changes before building the release`n$dirty" }
    $commit = git rev-parse --verify HEAD
    if ($LASTEXITCODE -or !$commit) { throw 'No source commit found.' }
    return $commit
}
$sourceCommit = Confirm-ReleaseSource

# Always build from the current tree. The hashes below are calculated from the
# archives that contain these exact binaries, not from an earlier build.
& .\build.cmd
if ($LASTEXITCODE) { throw 'App build failed' }
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'desktop-setup.ps1') -SkipBuild
if ($LASTEXITCODE) { throw 'Setup build failed' }
if (!(Test-Path (Join-Path $PSScriptRoot 'bin\EdgeIslandSetup.exe'))) {
    throw 'Setup build did not produce bin\EdgeIslandSetup.exe'
}

if ((Confirm-ReleaseSource) -ne $sourceCommit) { throw 'Source changed during the build.' }
foreach ($exe in @('bin\EdgeIsland.exe','bin\EdgeIslandSetup.exe')) {
    if ((Get-Item -LiteralPath $exe).VersionInfo.FileVersion -ne "$Version.0") {
        throw "Wrong file version in $exe"
    }
}
$null = New-Item -ItemType Directory -Path $Release -Force
Compress-Archive -LiteralPath (Join-Path $PSScriptRoot 'bin\EdgeIslandSetup.exe') -DestinationPath $AppZip -CompressionLevel Optimal -Force
& git archive --format=zip --output=$SourceZip $sourceCommit
if ($LASTEXITCODE) { throw 'git archive failed' }

$lines = @()
foreach ($zip in @($AppZip, $SourceZip)) {
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $lines += "$hash  $([IO.Path]::GetFileName($zip))"
}
[IO.File]::WriteAllText((Join-Path $Release 'SHA256SUMS.txt'), ($lines -join "`n") + "`n", [Text.Encoding]::ASCII)

Write-Host ''
Write-Host "Version: $Version"
Get-Content (Join-Path $Release 'SHA256SUMS.txt')
Get-ChildItem $Release -File | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
