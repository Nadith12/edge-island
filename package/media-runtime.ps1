# Build a private x64 runtime from trusted, versioned releases. The download
# cache is disposable and is always checked before any executable is used.
param([switch]$Bundle)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$root=Split-Path -Parent $PSScriptRoot
$cache=Join-Path $root 'build\media-cache'
$bin=Join-Path $root 'bin'
$build=Join-Path $root 'build\desktop-setup'
$null=New-Item -ItemType Directory -Path $cache,$bin,$build -Force

# vcvars can inherit a PowerShell Core module path on a Windows PowerShell
# build. Compute the digest without depending on module auto-discovery.
function Get-MediaDigest([string]$Path) {
    $sha=[Security.Cryptography.SHA256]::Create()
    try {
        $stream=[IO.File]::OpenRead($Path)
        try {return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','')}
        finally {$stream.Dispose()}
    } finally {$sha.Dispose()}
}

function Get-VerifiedFile([string]$Name,[string]$Url,[string]$Hash) {
    $path=Join-Path $cache $Name
    if ((Test-Path -LiteralPath $path) -and (Get-MediaDigest $path) -eq $Hash) {return $path}
    $temp="$path.$([Guid]::NewGuid()).partial"
    try {
        Write-Host "Fetching $Name"
        & curl.exe --fail --location --silent --show-error --proto '=https' --retry 2 --max-time 600 --output $temp $Url
        if ($LASTEXITCODE -ne 0) {throw "Download failed for $Name"}
        if ((Get-MediaDigest $temp) -ne $Hash) {throw "SHA-256 mismatch for $Name"}
        Move-Item -LiteralPath $temp -Destination $path -Force
    } finally {
        if (Test-Path -LiteralPath $temp) {Remove-Item -LiteralPath $temp -Force}
    }
    return $path
}

$vlc=Get-VerifiedFile 'vlc.zip' 'https://download.videolan.org/pub/videolan/vlc/3.0.24/win64/vlc-3.0.24-win64.zip' 'FCF30850371AD10C9373CC4F0F4501E7DEE49E3E9AE9F20C72FB2661A1CA6323'
$deno=Get-VerifiedFile 'deno.zip' 'https://github.com/denoland/deno/releases/download/v2.9.9/deno-x86_64-pc-windows-msvc.zip' 'EFDEB5D780FABA02B4AF2DDDAAAE6B360C188F97F0E43774DF56E0240B7AEADE'
$tools=@(
    Get-VerifiedFile 'yt-dlp.exe' 'https://github.com/yt-dlp/yt-dlp/releases/download/2026.12.12/yt-dlp.exe' '4ECF269CF8D492DF9A1E5C8B52658A2B531BB18CB7739045229707FA3D8C76B6'
    Get-VerifiedFile 'deno-LICENSE.txt' 'https://raw.githubusercontent.com/denoland/deno/v2.9.9/LICENSE.md' 'F62497FFFECC0852960C8D3E6934B9DB86D16396E9B604072E923892CAE3A588'
    Get-VerifiedFile 'yt-dlp-LICENSE.txt' 'https://raw.githubusercontent.com/yt-dlp/yt-dlp/2026.12.12/LICENSE' '7E12E5DF4BAE12CB21581BA157CED20E1986A0508DD10D0E8A4AB9A4CF94E85C'
    Get-VerifiedFile 'yt-dlp-THIRD_PARTY_LICENSES.txt' 'https://raw.githubusercontent.com/yt-dlp/yt-dlp/2026.12.12/THIRD_PARTY_LICENSES.txt' '510233B06AB5222B087D3384AC82EE3F369FDE9991FB71E08175D88B72383584'
    Get-VerifiedFile 'GPLv3.txt' 'https://www.gnu.org/licenses/gpl-3.0.txt' '3972DC9744F6499F0F9B2DBF76696F2AE7AD8AF9B23DDE66D6AF86C9DFB36986'
)

# Only files explicitly selected from the verified downloads enter the archive.
# A stray DLL or browser profile in the developer's bin folder must stay out.
$runtimeFiles=[Collections.Generic.List[string]]::new()
function Expand-MediaFiles([string]$Path,[string]$Pattern,[string]$Folder) {
    $archive=[IO.Compression.ZipFile]::OpenRead($Path)
    try {
        foreach ($entry in $archive.Entries) {
            if ($entry.FullName -notmatch $Pattern) {continue}
            $name="$Folder/$($Matches[1])"
            $output=Join-Path $bin $name
            $null=[IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($output))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$output,$true)
            $runtimeFiles.Add($name)
        }
    } finally {$archive.Dispose()}
}
Expand-MediaFiles $vlc '^vlc-3\.0\.24/(libvlc(?:core)?\.dll|AUTHORS\.txt|COPYING\.txt|plugins/[^/]+/[^/]+\.dll)$' 'vlc'
Expand-MediaFiles $deno '^(deno\.exe)$' 'tools'
foreach ($tool in $tools) {
    $name='tools/'+[IO.Path]::GetFileName($tool)
    Copy-Item -LiteralPath $tool -Destination (Join-Path $bin $name) -Force
    $runtimeFiles.Add($name)
}
foreach ($required in 'vlc/libvlc.dll','vlc/libvlccore.dll','vlc/plugins/codec/libavcodec_plugin.dll',
                     'vlc/COPYING.txt','vlc/AUTHORS.txt','tools/yt-dlp.exe','tools/deno.exe',
                     'tools/deno-LICENSE.txt','tools/yt-dlp-LICENSE.txt','tools/yt-dlp-THIRD_PARTY_LICENSES.txt','tools/GPLv3.txt') {
    if (!$runtimeFiles.Contains($required)) {throw "Missing media component $required"}
}
# Both installer types use the exact same verified file list. Never include a
# stray DLL or plugin cache that was written to bin by a previous local run.
$mapping=foreach ($name in $runtimeFiles) {
    $path=$name.Replace('/','\')
    '"bin\{0}" "{0}"' -f $path
}
[IO.File]::WriteAllLines((Join-Path $root 'build\media-files.txt'),[string[]]$mapping,[Text.Encoding]::ASCII)
if ($Bundle) {
    $zipPath=Join-Path $build 'MediaRuntime.zip'
    $archive=[IO.Compression.ZipArchive]::new([IO.File]::Create($zipPath),[IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($name in $runtimeFiles) {
            $null=[IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,(Join-Path $bin $name),$name)
        }
    } finally {$archive.Dispose()}
    [IO.File]::WriteAllText("$zipPath.sha256",(Get-MediaDigest $zipPath),[Text.Encoding]::ASCII)
}
Write-Host "Prepared $($runtimeFiles.Count) private media files."
