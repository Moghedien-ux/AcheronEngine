# Gets dstorage.dll and dstoragecore.dll of Microsoft DirectStorage 1.4.0 from nuget.org into External\DirectStorage\bin.
#   powershell -NoProfile -ExecutionPolicy Bypass -File Tools\fetch_directstorage.ps1
# Optional: with them packages are compressed and load faster. By using them you accept Microsoft's terms: External\DirectStorage\LICENSE.txt.
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$sha = '0838e7f71b14acfbd1ac7ecc5e943f6c95e4f4e679e8a67f8ff6e7c102414321'
$to = Join-Path $PSScriptRoot '..\External\DirectStorage\bin'
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("dstorage_" + [guid]::NewGuid().ToString('N') + '.zip')
try {
  Invoke-WebRequest 'https://api.nuget.org/v3-flatcontainer/microsoft.direct3d.directstorage/1.4.0/microsoft.direct3d.directstorage.1.4.0.nupkg' -OutFile $tmp -UseBasicParsing
  if ((Get-FileHash $tmp -Algorithm SHA256).Hash -ne $sha) { throw 'The package has another checksum than expected; nothing was installed.' }
  Add-Type -AssemblyName System.IO.Compression.FileSystem
  New-Item -ItemType Directory -Force $to | Out-Null
  $zip = [IO.Compression.ZipFile]::OpenRead($tmp)
  try {
    foreach ($n in 'dstorage.dll', 'dstoragecore.dll') {
      $e = $zip.Entries | Where-Object { $_.FullName -match "/x64/$n`$" } | Select-Object -First 1
      if (-not $e) { throw "$n is not in the package" }
      [IO.Compression.ZipFileExtensions]::ExtractToFile($e, (Join-Path $to $n), $true)
      "$n -> External\DirectStorage\bin"
    }
  } finally { $zip.Dispose() }
} finally { if (Test-Path $tmp) { Remove-Item $tmp } }
'Build again, so that the DLLs are copied next to the programs.'
