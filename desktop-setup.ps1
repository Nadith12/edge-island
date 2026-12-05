$ErrorActionPreference='Stop'
Set-Location -LiteralPath $PSScriptRoot
if(!(Test-Path bin\EdgeIsland.exe) -or !(Test-Path bin\NotificationAccess.exe)){& .\build.cmd;if($LASTEXITCODE){exit $LASTEXITCODE}}
$kit=Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin" -Directory | Where-Object {$_.Name -match '^10\.' -and (Test-Path "$($_.FullName)\x64\makeappx.exe")} | Sort-Object {[version]$_.Name} -Descending | Select-Object -First 1
if(!$kit){throw 'Windows SDK tools required'}
$tools=Join-Path $kit.FullName 'x64'
$build=Join-Path $PSScriptRoot 'build\desktop-setup'
$null=New-Item -ItemType Directory -Path $build -Force
# Only changes to the Windows identity or permission helper require a new registration.
[xml]$doc=Get-Content package\AppxManifest.xml -Raw
$doc.Package.Identity.Version='1.2.0.0'
$uap10='http://schemas.microsoft.com/appx/manifest/uap/windows10/10'
$doc.DocumentElement.SetAttribute('xmlns:uap10',$uap10)
$doc.DocumentElement.SetAttribute('IgnorableNamespaces',$doc.Package.IgnorableNamespaces+' uap10')
$allow=$doc.CreateElement('uap10','AllowExternalContent',$uap10)
$allow.InnerText='true'
$null=$doc.Package.Properties.AppendChild($allow)
$app=$doc.SelectSingleNode("//*[local-name()='Application' and @Id='Desktop']")
$app.RemoveAttribute('EntryPoint')
foreach($field in @(@('RuntimeBehavior','win32App'),@('TrustLevel','mediumIL'))){
    $attr=$doc.CreateAttribute('uap10',$field[0],$uap10)
    $attr.Value=$field[1];$null=$app.Attributes.Append($attr)
}
$doc.Save("$build\AppxManifest.xml")
$lines=@('[Files]',('"'+$build+'\AppxManifest.xml" "AppxManifest.xml"'),'"bin\NotificationAccess.exe" "NotificationAccess.exe"')
foreach($f in Get-ChildItem package\Assets -File){$lines+='"'+$f.FullName+'" "Assets\'+$f.Name+'"'}
Set-Content "$build\map.txt" $lines -Encoding Unicode
& "$tools\MakeAppx.exe" pack /nv /f "$build\map.txt" /p "$build\Identity.msix" /o
if($LASTEXITCODE){throw 'Identity package build failed'}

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
& $csc "/reference:$metadata" "/reference:$($facade.FullName)" "/reference:$runtime\System.Runtime.WindowsRuntime.dll" /nologo /target:winexe /platform:x64 /optimize+ /reference:System.Windows.Forms.dll /reference:Microsoft.CSharp.dll "/win32icon:$build\EdgeIsland.ico" /resource:bin\EdgeIsland.exe,EdgeIsland.exe "/resource:$build\EdgeIsland.ico,EdgeIsland.ico" "/resource:$build\Identity.msix,Identity.msix" /resource:package\Assets\Island44.png,Island44.png /resource:package\Assets\Island150.png,Island150.png /resource:package\Assets\Store.png,Store.png /out:bin\EdgeIslandSetup.exe package\DesktopSetup.cs
if($LASTEXITCODE){throw 'Setup build failed'}
