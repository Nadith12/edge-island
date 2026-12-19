# Read the managed setup payload without invoking its entry point.
# Use -Archives on a clean release checkout, -Msix after package.cmd.
param([Parameter(Mandatory=$true)][string]$Root,[switch]$Archives,[switch]$Msix,[switch]$ExerciseUpgrade)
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
foreach($resource in 'MediaRuntime.zip','MediaRuntime.zip.sha256'){
    Confirm-Stream $assembly.GetManifestResourceStream($resource) "build\desktop-setup\$resource"
}
$runtime=Join-Path $Root 'build\desktop-setup\MediaRuntime.zip'
if ((Get-FileHash -LiteralPath $runtime).Hash -ne [IO.File]::ReadAllText("$runtime.sha256")){throw 'Media runtime checksum mismatch'}
$zip=[IO.Compression.ZipFile]::OpenRead($runtime)
try {
    $mediaFiles=@($zip.Entries | ForEach-Object {$_.FullName})
    foreach($entry in $zip.Entries){
        Confirm-Stream $entry.Open() ("bin\" + $entry.FullName)
    }
    foreach($file in 'vlc/libvlc.dll','vlc/libvlccore.dll','vlc/plugins/codec/libavcodec_plugin.dll',
                     'vlc/COPYING.txt','vlc/AUTHORS.txt','tools/yt-dlp.exe','tools/deno.exe',
                     'tools/deno-LICENSE.txt','tools/yt-dlp-LICENSE.txt','tools/yt-dlp-THIRD_PARTY_LICENSES.txt','tools/GPLv3.txt'){
        if (!$zip.GetEntry($file)){throw "Missing runtime file $file"}
    }
    Write-Output "All 7 setup resources and $($zip.Entries.Count) runtime files match the build."
} finally {$zip.Dispose()}
if($ExerciseUpgrade){
    # Only call the file-placement helpers. Never call Main, Install, a launch
    # action, or any process, package, registry or desktop shortcut code.
    $setup=$assembly.GetType('DesktopSetup',$true)
    $flags=[Reflection.BindingFlags]'Static,NonPublic'
    $extract=$setup.GetMethod('ExtractMedia',$flags)
    $upgrade=$setup.GetMethod('UpgradeFiles',$flags)
    $restore=$setup.GetMethod('RestoreFiles',$flags)
    $parent=[IO.Path]::GetFullPath((Join-Path $Root 'build'))
    $sandbox=Join-Path $parent ("upgrade-test-"+[Guid]::NewGuid().ToString('N'))
    $stage=[IO.Path]::Combine($sandbox,'stage')
    $destination=[IO.Path]::Combine($sandbox,'Edge Island')
    $backup=[IO.Path]::Combine($sandbox,'previous')
    $installed=[Collections.Generic.Stack[string]]::new()
    $cwd=[Environment]::CurrentDirectory
    try{
        $null=New-Item -ItemType Directory -Path $destination,$stage
        $app=Join-Path $destination 'EdgeIsland.exe'
        $old=Join-Path $destination 'EdgeIsland.ico'
        $untouched=Join-Path $destination 'keep.txt'
        foreach($file in $app,$old,$untouched){[IO.File]::WriteAllText($file,'previous')}
        $extract.Invoke($null,@($stage))
        Copy-Item -LiteralPath "$Root\bin\EdgeIsland.exe","$Root\build\desktop-setup\EdgeIsland.ico" -Destination $stage
        # Simulate a detached browser retaining the install folder as its CWD.
        [Environment]::CurrentDirectory=$destination
        $upgrade.Invoke($null,@($stage,$destination,$backup,$installed))
        if($installed.Count -ne ($mediaFiles.Count+2) -or $installed.Peek() -ne 'EdgeIsland.exe'){
            throw 'The executable must be installed last, after the complete runtime.'
        }
        foreach($file in @('EdgeIsland.exe')+$mediaFiles){
            Confirm-Stream ([IO.File]::OpenRead((Join-Path $destination $file))) ("bin\"+$file)
        }
        $restore.Invoke($null,@($destination,$backup,$installed))
        foreach($file in $app,$old,$untouched){
            if([IO.File]::ReadAllText($file) -ne 'previous'){throw "Rollback changed $file"}
        }
        if(@(Get-ChildItem -LiteralPath $destination -File -Recurse).Count -ne 3){throw 'Rollback left unowned runtime files'}

        # A locked executable should fail after the two earlier writes. Restore
        # the previous icon, remove the new file, and preserve unrelated files.
        foreach($file in 'EdgeIsland.exe','EdgeIsland.ico','new.txt'){[IO.File]::WriteAllText((Join-Path $stage $file),'replacement')}
        $locked=[IO.File]::Open($app,'Open','Read','None')
        $failed=$false
        try{
            $upgrade.Invoke($null,@($stage,$destination,$backup,$installed))
        }catch{
            if($_.Exception.GetBaseException() -isnot [IO.IOException]){throw}
            $failed=$true
        }finally{$locked.Dispose()}
        if(!$failed -or $installed.Count -ne 2){throw 'Locked executable did not interrupt the expected upgrade step'}
        $restore.Invoke($null,@($destination,$backup,$installed))
        foreach($file in $app,$old,$untouched){
            if([IO.File]::ReadAllText($file) -ne 'previous'){throw "Failed upgrade changed $file"}
        }
        if(Test-Path -LiteralPath "$destination\new.txt"){throw 'Partial upgrade rollback left new files'}
        Write-Output 'Isolated extraction, directory-in-use upgrade and locked-executable rollback passed.'
    }finally{
        [Environment]::CurrentDirectory=$cwd
        if(Test-Path -LiteralPath $sandbox){
            $actual=(Resolve-Path -LiteralPath $sandbox).Path
            if([IO.Path]::GetDirectoryName($actual) -ne $parent -or [IO.Path]::GetFileName($actual) -notmatch '^upgrade-test-[0-9a-f]{32}$'){
                throw 'Refusing to remove an unexpected test path.'
            }
            Remove-Item -LiteralPath $actual -Recurse -Force
        }
    }
}
if($Msix){
    $zip=[IO.Compression.ZipFile]::OpenRead((Join-Path $Root 'bin\EdgeIsland.msix'))
    try {
        foreach($exe in @('EdgeIsland.exe','NotificationAccess.exe')+$mediaFiles){
            Confirm-Stream $zip.GetEntry($exe).Open() "bin\$exe"
        }
        if(!$zip.GetEntry('AppxManifest.xml')){throw 'Missing MSIX manifest'}
        Write-Output 'MSIX includes the manifest, both exact executables and the verified media runtime.'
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
