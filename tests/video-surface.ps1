# Run from the repository root with a built native harness. Displays a silent test pattern.
$ErrorActionPreference='Stop'
$dir=Join-Path $env:TEMP ('EdgeIsland-surface-'+[Guid]::NewGuid())
New-Item -ItemType Directory -Path $dir | Out-Null
$html=Join-Path $dir 'test.html'
Set-Content $html '<title>EdgeIslandVideoFixture</title><style>body{margin:0;background:#ee0000}video{position:fixed;inset:0;width:100vw;height:100vh;object-fit:cover}</style><video muted autoplay></video><script>const c=document.createElement("canvas"),ctx=c.getContext("2d");function draw(){document.title="EdgeIslandVideoFixture "+Math.round((outerHeight-innerHeight-(outerWidth-innerWidth)/2)*devicePixelRatio)+" "+innerWidth+" "+innerHeight+" "+Date.now();ctx.fillStyle="rgb(0,230,"+(Date.now()%220)+")";ctx.fillRect(0,0,300,150);requestAnimationFrame(draw)}draw();document.querySelector("video").srcObject=c.captureStream(30)</script>'
$browser=Start-Process -FilePath 'C:\Program Files\BraveSoftware\Brave-Browser\Application\brave.exe' -ArgumentList @("--app=$(([uri]$html).AbsoluteUri)","--user-data-dir=$dir\browser",'--disable-gpu','--disable-backgrounding-occluded-windows','--disable-renderer-backgrounding','--disable-features=CalculateNativeWinOcclusion','--disable-sync','--no-first-run','--disable-background-networking','--mute-audio','--window-position=180,180','--window-size=720,480') -PassThru
try {
for($i=0;$i -lt 60;$i++){Start-Sleep -Milliseconds 200;$browser.Refresh();if($browser.MainWindowTitle -like '*EdgeIslandVideoFixture*'){break}}
if(!$browser.MainWindowHandle){throw 'No isolated browser window'}
Start-Sleep -Milliseconds 750
& .\work\island_harness8.exe --video-surface $browser.MainWindowHandle.ToInt64()
$result=$LASTEXITCODE
}finally{if(!$browser.HasExited){Stop-Process -Id $browser.Id}}
exit $result
