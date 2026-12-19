param([switch]$SkipBuild)
$ErrorActionPreference='Stop'
Set-Location -LiteralPath $PSScriptRoot
if(!$SkipBuild){& .\build.cmd;if($LASTEXITCODE){exit $LASTEXITCODE}}
if(!(Test-Path -LiteralPath bin\EdgeIsland.exe -PathType Leaf)){throw 'Build EdgeIsland.exe first'}
& (Join-Path $PSScriptRoot 'package\media-runtime.ps1') -Bundle
$kit=Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Directory | Where-Object {$_.Name -match '^10\.' -and (Test-Path "$($_.FullName)\x64\makeappx.exe")} | Sort-Object {[version]$_.Name} -Descending | Select-Object -First 1
if(!$kit){throw 'Windows SDK tools required'}
$build=Join-Path $PSScriptRoot 'build\desktop-setup'
$null=New-Item -ItemType Directory -Path $build -Force
# PNG-compressed multi-size Windows icon from the app's own artwork.
$icon=[IO.BinaryWriter]::new([IO.File]::Create("$build\EdgeIsland.ico"))
try{
    $images=@(44,150|ForEach-Object{[IO.File]::ReadAllBytes("$PSScriptRoot\package\Assets\Island$_.png") | Write-Output -NoEnumerate})
    $icon.Write([uint16]0);$icon.Write([uint16]1);$icon.Write([uint16]$images.Count)
    $offset=6+16*$images.Count
    for($i=0;$i -lt $images.Count;$i++){
        $size=@(44,150)[$i];$icon.Write([byte]$size);$icon.Write([byte]$size);$icon.Write([uint16]0)
        $icon.Write([uint16]1);$icon.Write([uint16]32);$icon.Write([uint32]$images[$i].Length);$icon.Write([uint32]$offset)
        $offset+=$images[$i].Length
    }
    foreach($image in $images){$icon.Write([byte[]]$image)}
}finally{$icon.Dispose()}
$csc=Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$runtime=Split-Path $csc
$metadata=Join-Path (Split-Path (Split-Path $kit.FullName)) ("UnionMetadata\"+$kit.Name+"\Windows.winmd")
$facade=Get-ChildItem "$env:windir\Microsoft.NET\assembly\GAC_MSIL\System.Runtime\*\System.Runtime.dll" | Select-Object -First 1
$media=@('/reference:System.IO.Compression.dll',"/resource:$build\MediaRuntime.zip,MediaRuntime.zip","/resource:$build\MediaRuntime.zip.sha256,MediaRuntime.zip.sha256")
& $csc @media "/reference:$metadata" "/reference:$($facade.FullName)" "/reference:$runtime\System.Runtime.WindowsRuntime.dll" /nologo /target:winexe /platform:x64 /optimize+ /reference:System.Windows.Forms.dll /reference:Microsoft.CSharp.dll "/win32icon:$build\EdgeIsland.ico" /resource:bin\EdgeIsland.exe,EdgeIsland.exe "/resource:$build\EdgeIsland.ico,EdgeIsland.ico" /resource:package\Assets\Island44.png,Island44.png /resource:package\Assets\Island150.png,Island150.png /resource:package\Assets\Store.png,Store.png /out:bin\EdgeIslandSetup.exe package\DesktopSetup.cs
if($LASTEXITCODE){throw 'Setup build failed'}
