# Read the managed setup payload without invoking its entry point.
# Use -Archives on a clean release checkout, -Msix after package.cmd.
param([Parameter(Mandatory=$true)][string]$Root,[switch]$Archives,[switch]$Msix)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$Root=(Resolve-Path -LiteralPath $Root).Path
function Confirm-Stream([IO.Stream]$Stream,[string]$File) {
    if(!$Stream){throw "Missing data for $File"}
    try {
        $hash=(Get-FileHash -InputStream $Stream -Algorithm SHA256).Hash
        if($hash -ne (Get-FileHash -LiteralPath (Join-Path $Root $File)).Hash){throw "Mismatched content for $File"}
    } finally {$Stream.Dispose()}
}
$setupFile=Join-Path $Root 'bin\EdgeIslandSetup.exe'
$assembly=[Reflection.Assembly]::Load([IO.File]::ReadAllBytes($setupFile))
Confirm-Stream $assembly.GetManifestResourceStream('EdgeIsland.exe') 'bin\EdgeIsland.exe'
Confirm-Stream $assembly.GetManifestResourceStream('EdgeIsland.ico') 'build\desktop-setup\EdgeIsland.ico'
foreach($asset in 'Island44.png','Island150.png','Store.png'){
    Confirm-Stream $assembly.GetManifestResourceStream($asset) "package\Assets\$asset"
}
Write-Output 'All 5 setup resources match the build.'
if($Msix){
    $zip=[IO.Compression.ZipFile]::OpenRead((Join-Path $Root 'bin\EdgeIsland.msix'))
    try {
        foreach($exe in 'EdgeIsland.exe','NotificationAccess.exe'){
            Confirm-Stream $zip.GetEntry($exe).Open() "bin\$exe"
        }
        if(!$zip.GetEntry('AppxManifest.xml')){throw 'Missing MSIX manifest'}
        Write-Output 'MSIX includes manifest and both exact executables.'
    } finally {$zip.Dispose()}
}
if($Archives) {
    $dir=Join-Path $Root 'release'
    $lines=Get-Content -LiteralPath (Join-Path $dir 'SHA256SUMS.txt')
    if($lines.Count -ne 2){throw 'Expected both archive checksums'}
    foreach($line in $lines){
        if($line -notmatch '^([a-f0-9]{64})  (EdgeIsland-[0-9.]+-(win64|source)\.zip)$'){throw 'Invalid checksum entry'}
        $file=Join-Path $dir $Matches[2]
        if((Get-FileHash -LiteralPath $file).Hash -ne $Matches[1]){throw "Checksum mismatch $file"}
        $zip=[IO.Compression.ZipFile]::OpenRead($file)
        try{
            if($Matches[3] -eq 'win64'){
                if($zip.Entries.Count -ne 1){throw 'Unexpected executable ZIP entries'}
                Confirm-Stream $zip.GetEntry('EdgeIslandSetup.exe').Open() 'bin\EdgeIslandSetup.exe'
            }else{
                $tracked=@(git -C $Root ls-tree -r --name-only HEAD)
                if($LASTEXITCODE -or !$tracked.Count){throw 'Could not list the built commit'}
                $files=@($zip.Entries | Where-Object {$_.Name} | ForEach-Object {$_.FullName})
                if(Compare-Object $tracked $files){throw 'Source ZIP file list differs from the built commit'}
                Write-Output "All $($tracked.Count) tracked source files present."
            }
        }finally{$zip.Dispose()}
    }
    Write-Output 'Both archive hashes and installer ZIP contents match.'
}
