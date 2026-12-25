# ==========================================================================
#  Screenshot: run the editor N frames and save the viewport as PNG.
#    powershell -ExecutionPolicy Bypass -File Tools\dev\shot.ps1 -Name clouds -Args "--phase3-demo --camera 6,30,10,5.49,0.15" -Frames 200
#  Output: Tools\logs\shots\<Name>.png (viewport crop) and <Name>.bmp (full window).
#  Look at the PNG before claiming a visual feature works.
# ==========================================================================
param([Parameter(Mandatory)][string]$Name, [string]$Args = "", [int]$Frames = 120)
# Shared GPU lock (one build, validation, screenshot or benchmark at a time).
. "$PSScriptRoot\lib\common.ps1"
$gpuTok = Enter-GpuLock 'shot'
try {
$root = Resolve-Path "$PSScriptRoot\..\.."
$o = Join-Path $root "Tools\logs\shots"
New-Item -ItemType Directory -Force $o | Out-Null
Set-Location (Join-Path $root "build-acheron")
$argList = @("--frames", "$Frames", "--screenshot", "$o\$Name.bmp") + ($Args -split ' ' | Where-Object { $_ -ne '' })
& .\AcheronStudio.exe @argList > "$o\$Name.log" 2>&1
"$Name rc=$LASTEXITCODE"
Add-Type -AssemblyName System.Drawing
$i = [System.Drawing.Image]::FromFile("$o\$Name.bmp")
$c = New-Object System.Drawing.Bitmap 800, 492
$g = [System.Drawing.Graphics]::FromImage($c)
# The default 1680x980 editor layout puts the 798x491 viewport at (380,110).
$g.DrawImage($i, (New-Object System.Drawing.Rectangle 0, 0, 800, 492), (New-Object System.Drawing.Rectangle 380, 110, 800, 492), [System.Drawing.GraphicsUnit]::Pixel)
$c.Save("$o\$Name.png", [System.Drawing.Imaging.ImageFormat]::Png)
$i.Dispose(); $g.Dispose(); $c.Dispose()
Select-String -CaseSensitive -Path "$o\$Name.log" -Pattern "ERROR|validation errors" | Select-Object -First 8 | ForEach-Object { $_.Line }
} finally { Exit-GpuLock $gpuTok }
