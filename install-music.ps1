# Installs Edge Island Music for the current user. No administrator rights.
#
# It adds a `music` folder next to the existing Edge Island install and a Start
# menu entry, and touches nothing else: the taskbar app, its installer, its
# settings and its shortcut are left exactly as they were. Removing the folder
# and the shortcut restores the previous state completely.
param([switch]$Uninstall, [switch]$NoStart)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

# Deliberately a sibling of the taskbar app's folder, not a subfolder of it:
# EdgeIslandSetup.exe stages and swaps the whole `Programs\Edge Island` folder
# on upgrade, which would delete anything living inside it.
$dest = Join-Path $env:LOCALAPPDATA 'Programs\Edge Island Music'
$target = Join-Path $dest 'EdgeIslandMusic.exe'
$shortcutPath = Join-Path ([Environment]::GetFolderPath('StartMenu')) 'Programs\Edge Island Music.lnk'

function Stop-Installed {
    if (Test-Path $target) {
        # Ask the running copy to quit, so the pane closes gracefully instead of
        # being killed while Brave writes to its profile.
        Start-Process -FilePath $target -ArgumentList '--quit' -ErrorAction SilentlyContinue | Out-Null
        for ($i = 0; $i -lt 20; $i++) {
            if (-not (Get-Process -Name 'EdgeIslandMusic' -ErrorAction SilentlyContinue)) { break }
            Start-Sleep -Milliseconds 250
        }
    }
    Get-Process -Name 'EdgeIslandMusic' -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $target } |
        ForEach-Object {
            Write-Host "Stopping installed copy (pid $($_.Id))"
            Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
        }
    Start-Sleep -Milliseconds 800
}

if ($Uninstall) {
    Stop-Installed
    if (Test-Path $shortcutPath) { Remove-Item $shortcutPath -Force; Write-Host "Removed $shortcutPath" }
    if (Test-Path $dest) { Remove-Item $dest -Recurse -Force; Write-Host "Removed $dest" }
    Write-Host 'Edge Island Music removed. Your Brave profile and the pane session are kept in'
    Write-Host "  $(Join-Path $env:LOCALAPPDATA 'EdgeIsland\music')"
    Write-Host 'Delete that folder too if you want the sign-in and playlists forgotten.'
    exit 0
}

if (!(Test-Path (Join-Path $PSScriptRoot 'bin\EdgeIslandMusic.exe'))) {
    Write-Host 'Building Edge Island Music...'
    & cmd.exe /c (Join-Path $PSScriptRoot 'build-music.cmd')
    if ($LASTEXITCODE) { throw 'Build failed' }
}

Stop-Installed
$null = New-Item -ItemType Directory -Path $dest -Force
if (Test-Path $target) {
    Copy-Item $target (Join-Path $dest 'EdgeIslandMusic.previous.exe') -Force
    Write-Host "Previous copy kept as $(Join-Path $dest 'EdgeIslandMusic.previous.exe')"
}
Copy-Item (Join-Path $PSScriptRoot 'bin\EdgeIslandMusic.exe') $target -Force
Copy-Item (Join-Path $PSScriptRoot 'docs\music-stage-1.md') (Join-Path $dest 'README.md') -Force -ErrorAction SilentlyContinue
Write-Host "Installed $target"

$shell = New-Object -ComObject WScript.Shell
$link = $shell.CreateShortcut($shortcutPath)
$link.TargetPath = $target
$link.WorkingDirectory = $dest
$link.Description = 'Edge Island Music'
$link.Save()
Write-Host "Shortcut: $shortcutPath"

if (-not $NoStart) {
    Start-Process -FilePath $target
    Write-Host 'Started Edge Island Music.'
}
