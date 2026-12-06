$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

$Version = '1.3.0'
$Release = Join-Path $PSScriptRoot 'release'
$AppZip = Join-Path $Release "EdgeIsland-$Version-win64.zip"
$SourceZip = Join-Path $Release "EdgeIsland-$Version-source.zip"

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
$SourceStage = Join-Path $Release 'source'
$null = New-Item -ItemType Directory -Path $AppStage
$null = New-Item -ItemType Directory -Path $SourceStage

Copy-Item (Join-Path $PSScriptRoot 'bin\EdgeIslandSetup.exe') (Join-Path $AppStage 'EdgeIslandSetup.exe')
Compress-Archive -Path (Join-Path $AppStage 'EdgeIslandSetup.exe') -DestinationPath $AppZip -CompressionLevel Optimal

$SourceItems = @('src', 'package', 'docs', 'build.cmd', 'desktop-setup.ps1', 'package.cmd', 'release.ps1', 'README.md', '.gitignore')
foreach ($item in $SourceItems) {
    $from = Join-Path $PSScriptRoot $item
    if (!(Test-Path $from)) { throw "Source item is missing: $item" }
    Copy-Item $from (Join-Path $SourceStage $item) -Recurse -Force
}
$SourcePaths = @(Get-ChildItem $SourceStage -Force | Select-Object -ExpandProperty FullName)
Compress-Archive -Path $SourcePaths -DestinationPath $SourceZip -CompressionLevel Optimal

$lines = @()
foreach ($zip in @($AppZip, $SourceZip)) {
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    $lines += "$hash  $([IO.Path]::GetFileName($zip))"
}
[IO.File]::WriteAllText((Join-Path $Release 'SHA256SUMS.txt'), ($lines -join "`n") + "`n", [Text.Encoding]::ASCII)

Remove-Item $AppStage -Recurse -Force
Remove-Item $SourceStage -Recurse -Force

Write-Host ''
Write-Host "Version: $Version"
Get-Content (Join-Path $Release 'SHA256SUMS.txt')
Get-ChildItem $Release -File | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
