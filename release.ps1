param(
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

$Version = '1.5.1'
$Release = Join-Path $PSScriptRoot 'release'
$AppZip = Join-Path $Release "EdgeIsland-$Version-win64.zip"
$SourceZip = Join-Path $Release "EdgeIsland-$Version-source.zip"

# Source must be committed first: the source archive is git archive HEAD, not a
# copy of whatever build residue happens to be in the working folder.
$dirty = git status --porcelain
if ($dirty) { throw "Commit source changes before building the release`n$dirty" }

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

if ($VerifyOnly) {
    Write-Host "Version $Version matches the app, setup, manifest, version resource and README."
    return
}

# Always build from the current tree. The hashes below are calculated from the
# archives that contain these exact binaries, not from an earlier build.
& .\build.cmd
if ($LASTEXITCODE) { throw 'App build failed' }
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'desktop-setup.ps1')
if ($LASTEXITCODE) { throw 'Setup build failed' }
if (!(Test-Path (Join-Path $PSScriptRoot 'bin\EdgeIslandSetup.exe'))) {
    throw 'Setup build did not produce bin\EdgeIslandSetup.exe'
}

if (Test-Path $Release) { Remove-Item $Release -Recurse -Force }
$null = New-Item -ItemType Directory -Path $Release

$AppStage = Join-Path $Release 'app'
$null = New-Item -ItemType Directory -Path $AppStage
Copy-Item (Join-Path $PSScriptRoot 'bin\EdgeIslandSetup.exe') (Join-Path $AppStage 'EdgeIslandSetup.exe')
Compress-Archive -Path (Join-Path $AppStage 'EdgeIslandSetup.exe') -DestinationPath $AppZip -CompressionLevel Optimal
Remove-Item $AppStage -Recurse -Force

& git archive --format=zip --output=$SourceZip HEAD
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
